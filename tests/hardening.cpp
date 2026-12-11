#include <luna/luna.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
int Checks = 0;
int Failures = 0;

void Check(bool Good, const char *Name) {
  ++Checks;
  if (!Good) {
    ++Failures;
    std::printf("FAIL: %s\n", Name);
  }
}

void TestConversions() {
  {
    luna::StateOptions Options;
    Options.StrictValueConversion = true;
    luna::State S(Options);
    Check(S.Execute("function cyc() local t = {} t.self = t return t end")
              .IsSuccess() &&
              !S.Call<luna::OwnedValue>("cyc").IsSuccess(),
          "strict conversion rejects cycles");
  }
  {
    luna::State S;
    (void)S.Execute("function cyc() local t = {} t.self = t return t end");
    const auto Result = S.Call<luna::OwnedValue>("cyc");
    Check(Result.IsSuccess() &&
              Result.Value().Field("self").IsTable(),
          "default conversion retains the legacy cycle cutoff");
  }
  {
    luna::StateOptions Options;
    Options.StrictValueConversion = true;
    luna::State S(Options);
    Check(S.Execute("function deep() local t = {} "
                    "for i = 1, 40 do t = { child = t } end return t end")
              .IsSuccess() &&
              !S.Call<luna::OwnedValue>("deep").IsSuccess(),
          "strict conversion rejects excessive depth");
  }
  {
    luna::OwnedTable Entries;
    Entries.Fields.push_back({"foo", 42});
    Entries.Keys.push_back({luna::OwnedValue::Number(7), "seven"});
    Entries.Items.push_back("first");
    luna::State S;
    Check(S.Set("table", luna::OwnedValue::FromTable(std::move(Entries)))
              .IsSuccess() &&
              S.Execute("assert(table.foo == 42 and table[7] == 'seven' "
                        "and table[1] == 'first')").IsSuccess(),
          "bulk constructed tables preserve values");
  }
  {
    luna::State S;
    Check(S.Execute("function large() local t = {} "
                    "for i = 1, 1000 do t['k' .. i] = i end "
                    "return t end").IsSuccess(),
          "large table fixture compiles");
    const auto Result = S.Call<luna::OwnedValue>("large");
    Check(Result.IsSuccess() && Result.Value().FieldCount() == 1000 &&
              Result.Value().Field("k900").AsNumber() == 900,
          "bulk table conversion handles a thousand fields");
  }
}

void TestSerialization() {
  {
    const std::pair<std::string_view, double> Numbers[] = {
        {"0", 0.0}, {"-0", -0.0}, {"1.25", 1.25},
        {"-1.5e2", -150.0}, {"9E+3", 9000.0}, {"3e-8", 3e-8}};
    bool Valid = true;
    for (const auto &[Text, Expected] : Numbers) {
      const auto Result = luna::FromJson(Text);
      Valid = Valid && Result.IsSuccess() &&
              Result.Value().AsNumber() == Expected;
    }
    Check(Valid && !luna::FromJson("1e9999").IsSuccess() &&
              !luna::FromJson("1.25extra").IsSuccess(),
          "JSON numbers parse portably and reject malformed or overflowed input");
  }
  {
    luna::SerializeOptions Limit;
    Limit.MaxEncodeBytes = 11;
    Check(!luna::Serialize(luna::OwnedValue::Number(42), Limit).IsSuccess(),
          "binary encoding enforces a tight output limit");
    Limit.MaxEncodeBytes = 12;
    Check(luna::Serialize(luna::OwnedValue::Number(42), Limit).IsSuccess(),
          "binary encoding permits exactly the output length");
    Limit.MaxEncodeBytes = 30;
    Check(!luna::Serialize(luna::OwnedValue::Text(std::string(200, 'x')),
                           Limit).IsSuccess(),
          "binary encoding preflights long strings");
  }
  {
    luna::SerializeOptions Limit;
    Limit.MaxJsonOutputBytes = 3;
    Check(!luna::ToJson(luna::OwnedValue::Text("\t"), false, Limit).IsSuccess(),
          "JSON output bounds account for escaping");
    Limit.MaxJsonOutputBytes = 4;
    const auto Small = luna::ToJson(luna::OwnedValue::Text("\t"), false, Limit);
    Check(Small.IsSuccess() && Small.Value() == "\"\\t\"",
          "JSON output accepts an escaped string at the limit");
    Limit.MaxJsonOutputBytes = 10;
    Check(!luna::ToJson(luna::OwnedValue::Text(std::string(100, 'x')),
                        false, Limit).IsSuccess(),
          "JSON output rejects oversized strings without growing");
  }
  {
    luna::SerializeOptions Limit;
    Limit.MaxEncodeBytes = 20;
    Limit.MaxJsonOutputBytes = 12;
    luna::State S;
    Check(luna::RegisterSerialization(S.Bindings(), Limit).IsSuccess() &&
              S.Execute("assert(not pcall(serialize.encode, "
                        "string.rep('x', 100))) "
                        "assert(not pcall(serialize.tojson, "
                        "string.rep('x', 100)))").IsSuccess(),
          "script binary and JSON output enforce configured limits");
  }
}

void TestModules() {
  {
    luna::StateOptions Options;
    Options.MaxModuleSourceBytes = 4;
    luna::State S(Options);
    Check(S.SetModuleLoader([](std::string_view)
                 -> std::optional<std::string> {
              return std::string("return 123");
            }).IsSuccess() &&
              !S.Execute("require('large')").IsSuccess(),
          "module loading rejects source over the configured byte limit");
  }
  {
    luna::StateOptions Options;
    Options.MaxLoadedModules = 1;
    luna::State S(Options);
    Check(S.SetModuleLoader([](std::string_view)
                 -> std::optional<std::string> {
              return std::string("return 2");
            }).IsSuccess() &&
              S.Execute("assert(require('first') == 2)").IsSuccess() &&
              !S.Execute("require('second')").IsSuccess() &&
              S.LoadedModules().size() == 1,
          "module count limit rejects another cached module");
  }
  {
    const auto Root = std::filesystem::temp_directory_path() /
                      "luna_limit_source_case";
    std::filesystem::create_directories(Root);
    {
      std::ofstream File(Root / "entry.luau", std::ios::binary);
      File << "return 1234567";
    }
    const auto Small = luna::DirectoryLoader(Root, 8);
    const auto Large = luna::DirectoryLoader(Root, 1024);
    luna::State S;
    const bool Ok =
        !Small("entry").has_value() &&
        Large("entry").has_value() &&
        S.SetModuleResolver(luna::DirectoryResolver(Root, {}, 8)).IsSuccess() &&
        !S.Execute("require('entry')").IsSuccess();
    std::filesystem::remove_all(Root);
    Check(Ok, "file-backed module loaders enforce source size caps");
  }
}

void TestCallbacksAndScheduling() {
  {
    int Errors = 0;
    luna::State *Pointer = nullptr;
    luna::StateOptions Options;
    Options.OnTaskError = [&](const luna::TaskFailure &) {
      ++Errors;
      if (Pointer)
        (void)Pointer->Spawn("afterError = true");
    };
    luna::State S(Options);
    Pointer = &S;
    (void)S.Spawn("error('bad')");
    Check(Errors == 1 && S.Get<bool>("afterError").ValueOr(false),
          "task error callbacks can start another task");
  }
  {
    luna::State S;
    (void)luna::RegisterTaskLibrary(S.Bindings());
    auto Pending = S.SpawnTask("wait(1)");
    bool AttemptedReset = true;
    Pending.OnDone([&](const luna::TaskHandle &) {
      AttemptedReset = S.Reset();
      (void)S.Spawn("fromDone = true");
    });
    S.Tick(1);
    Check(!AttemptedReset && S.Get<bool>("fromDone").ValueOr(false),
          "completion callback reentrancy keeps scheduler state valid");
  }
  {
    luna::State S;
    int Calls = 0;
    const bool Installed = S.SetModuleLoader(
        [&](std::string_view) -> std::optional<std::string> {
          ++Calls;
          if (!S.Execute("nestedFromLoader = true").IsSuccess())
            return std::nullopt;
          return std::string("return 7");
        }).IsSuccess();
    Check(Installed && S.Execute("assert(require('nested') == 7)").IsSuccess() &&
              Calls == 1 && S.Get<bool>("nestedFromLoader").ValueOr(false),
          "a module loader may safely enter a nested host call");
  }
  {
    luna::StateOptions Options;
    Options.MaxResumesPerTick = 1;
    luna::State S(Options);
    (void)luna::RegisterTaskLibrary(S.Bindings());
    auto First = S.SpawnTask(
        "a = 0 for i = 1, 8 do a += 1 wait(0) end");
    auto Second = S.SpawnTask(
        "b = 0 for i = 1, 8 do b += 1 wait(0) end");
    for (int Tick = 0; Tick < 10; ++Tick)
      S.Tick(0);
    Check(S.Get<double>("a").ValueOr(0) >= 4 &&
              S.Get<double>("b").ValueOr(0) >= 4,
          "round-robin ticks give progress to both zero-delay tasks");
  }
}
} // namespace

int main() {
  TestConversions();
  TestSerialization();
  TestModules();
  TestCallbacksAndScheduling();
  std::printf("%d hardening checks, %d failures\n", Checks, Failures);
  return Failures == 0 ? 0 : 1;
}
