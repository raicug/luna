#include <luna/luna.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

constexpr int kRuns = 5;

class Vector3 {
public:
  double X = 0.0;
  double Y = 0.0;
  double Z = 0.0;
};

class Small {
public:
  double A = 0.0;
  double B = 0.0;
};

class Counter {
public:
  double Total = 0.0;
  double Add(double Amount) { return Total += Amount; }
};

class Node {
public:
  double P[100]{};
  [[nodiscard]] double Get(int Index) const { return P[Index]; }
};
} // namespace

template <>
struct luna::detail::RegisteredClassTrait<Vector3> : std::true_type {};
template <>
struct luna::detail::RegisteredClassTrait<Small> : std::true_type {};
template <> struct luna::detail::RegisteredClassTrait<Node> : std::true_type {};
template <>
struct luna::detail::RegisteredClassTrait<Counter> : std::true_type {};

namespace {
struct Result {
  std::string Name;
  double BoundNs = 0.0;
  double RawNs = 0.0;
  double GateNs = 0.0;
};

std::vector<Result> Results;

template <class Fn> double Measure(std::size_t Work, Fn &&Runnable) {
  std::vector<double> Samples;
  Samples.reserve(kRuns);
  for (int Run = 0; Run < kRuns; ++Run) {
    const auto Start = Clock::now();
    Runnable();
    const auto Stop = Clock::now();
    const double Total =
        std::chrono::duration<double, std::nano>(Stop - Start).count();
    Samples.push_back(Total / static_cast<double>(Work));
  }

  std::sort(Samples.begin(), Samples.end());
  return Samples[Samples.size() / 2];
}

std::string Nanoseconds(double Value) {
  char Text[32];
  if (Value < 10.0)
    std::snprintf(Text, sizeof(Text), "%.1f ns", Value);
  else if (Value < 1e6)
    std::snprintf(Text, sizeof(Text), "%.0f ns", Value);
  else
    std::snprintf(Text, sizeof(Text), "%.2f ms", Value / 1e6);
  return Text;
}

int Print() {
  std::printf("\n%-44s %10s %10s %10s %10s\n", "workload (marginal cost)",
              "bound", "pure luau", "delta", "gate");
  std::printf("%s\n", std::string(90, '-').c_str());
  int Failed = 0;
  for (const Result &Entry : Results) {
    const double Delta = Entry.BoundNs - Entry.RawNs;
    const bool Ok = Delta <= Entry.GateNs;
    if (!Ok)
      ++Failed;
    std::printf("%-44s %10s %10s %10s %10s  %s\n", Entry.Name.c_str(),
                Nanoseconds(Entry.BoundNs).c_str(),
                Nanoseconds(Entry.RawNs).c_str(), Nanoseconds(Delta).c_str(),
                Nanoseconds(Entry.GateNs).c_str(), Ok ? "pass" : "FAIL");
  }

  std::printf("%s\n", std::string(90, '-').c_str());
  std::printf("%d of %zu gates met\n",
              static_cast<int>(Results.size()) - Failed, Results.size());
  return Failed;
}

// Machine-readable results so CI can archive them and a run can be compared
// with an earlier one.
bool WriteJson(const char *Path) {
  std::FILE *File = std::fopen(Path, "w");
  if (!File)
    return false;
  std::fprintf(File, "{\n  \"results\": [\n");
  for (std::size_t Index = 0; Index < Results.size(); ++Index) {
    const Result &Entry = Results[Index];
    const double Delta = Entry.BoundNs - Entry.RawNs;
    std::fprintf(File,
                 "    {\"name\": \"%s\", \"bound_ns\": %.3f, "
                 "\"raw_ns\": %.3f, \"delta_ns\": %.3f, \"gate_ns\": %.3f, "
                 "\"pass\": %s}%s\n",
                 Entry.Name.c_str(), Entry.BoundNs, Entry.RawNs, Delta,
                 Entry.GateNs, Delta <= Entry.GateNs ? "true" : "false",
                 Index + 1 < Results.size() ? "," : "");
  }
  std::fprintf(File, "  ]\n}\n");
  std::fclose(File);
  return true;
}

void PropertyRead() {
  constexpr std::size_t kIterations = 500000;
  double BoundNs = 0.0;
  {
    luna::State State;
    luna::BindingRegistry Registry = State.Bindings();
    luna::ClassBuilder<Node> Nodes =
        Registry.RegisterClass<Node>("Node", luna::StableTypeKey("bench.Node"));
    Nodes.Factory("new", []() { return Node{}; });
    for (int Index = 0; Index < 100; ++Index) {
      const std::string Name = "P" + std::to_string(Index);
      Nodes.Property(Name,
                     [Index](const Node &Self) { return Self.Get(Index); });
    }
    if (!Nodes.Commit().IsSuccess())
      return;

    BoundNs = Measure(kIterations, [&State]() {
      (void)State.Execute("local n = Node.new()\n"
                          "local Total = 0\n"
                          "for i = 1, 500000 do Total = Total + n.P37 end");
    });
  }

  double RawNs = 0.0;
  {
    luna::State State;
    RawNs = Measure(kIterations, [&State]() {
      (void)State.Execute(
          "local Store = {P37 = 0}\n"
          "local Node = {}\n"
          "Node.__index = function(self, Key) return Store[Key] end\n"
          "local n = setmetatable({}, Node)\n"
          "local Total = 0\n"
          "for i = 1, 500000 do Total = Total + n.P37 end");
    });
  }

  Results.push_back(
      Result{"property read, 100-member class", BoundNs, RawNs, 45.0});
}

void MethodCall() {
  constexpr std::size_t kIterations = 500000;
  double BoundNs = 0.0;
  {
    luna::State State;
    luna::BindingRegistry Registry = State.Bindings();
    luna::ClassBuilder<Counter> Counters = Registry.RegisterClass<Counter>(
        "Counter", luna::StableTypeKey("bench.Counter"));
    Counters.Factory("new", []() { return Counter{}; })
        .Method("Add", &Counter::Add);
    if (!Counters.Commit().IsSuccess())
      return;

    BoundNs = Measure(kIterations, [&State]() {
      (void)State.Execute("local c = Counter.new()\n"
                          "for i = 1, 500000 do c:Add(1) end");
    });
  }

  double RawNs = 0.0;
  {
    luna::State State;
    RawNs = Measure(kIterations, [&State]() {
      (void)State.Execute(
          "local Counter = {}\n"
          "Counter.__index = Counter\n"
          "function Counter:Add(n) self.Total += n return self.Total end\n"
          "local c = setmetatable({Total = 0}, Counter)\n"
          "for i = 1, 500000 do c:Add(1) end");
    });
  }

  Results.push_back(
      Result{"method call, member function", BoundNs, RawNs, 60.0});
}

void VectorAdd() {
  constexpr std::size_t kIterations = 500000;
  double BoundNs = 0.0;
  {
    luna::State State;
    luna::BindingRegistry Registry = State.Bindings();
    luna::ClassBuilder<Vector3> Vectors = Registry.RegisterClass<Vector3>(
        "Vec3", luna::StableTypeKey("bench.Vec3"));
    Vectors
        .Factory("new",
                 [](double X, double Y, double Z) { return Vector3{X, Y, Z}; })
        .Operator(luna::ClassOperator::Add,
                  [](const Vector3 &A, const Vector3 &B) {
                    return Vector3{A.X + B.X, A.Y + B.Y, A.Z + B.Z};
                  });
    if (!Vectors.Commit().IsSuccess())
      return;

    BoundNs = Measure(kIterations, [&State]() {
      (void)State.Execute("local a, b = Vec3.new(1,2,3), Vec3.new(4,5,6)\n"
                          "local c = a\n"
                          "for i = 1, 500000 do c = a + b end");
    });
  }

  double RawNs = 0.0;
  {
    luna::State State;
    RawNs = Measure(kIterations, [&State]() {
      (void)State.Execute(
          "local mt = {}\n"
          "mt.__add = function(x, y)\n"
          "  return setmetatable({x[1]+y[1], x[2]+y[2], x[3]+y[3]}, mt)\n"
          "end\n"
          "local a = setmetatable({1,2,3}, mt)\n"
          "local b = setmetatable({4,5,6}, mt)\n"
          "local c = a\n"
          "for i = 1, 500000 do c = a + b end");
    });
  }

  Results.push_back(Result{"Vector3 add operator", BoundNs, RawNs, 60.0});
}

void OwnedValueTable() {
  constexpr std::size_t kIterations = 200000;
  double BoundNs = 0.0;
  {
    luna::State State;
    luna::BindingRegistry Registry = State.Bindings();
    luna::ClassBuilder<Small> Sprites = Registry.RegisterClass<Small>(
        "Sprite", luna::StableTypeKey("b.Sprite"));
    Sprites.Factory("new", []() { return Small{}; });
    if (!Sprites.Commit().IsSuccess())
      return;

    Registry.RegisterFunction("build", []() {
      luna::OwnedValue Record = luna::OwnedValue::Table();
      Record.SetField("Name", luna::OwnedValue::Text("Square"));
      Record.SetField("Visible", luna::OwnedValue::Boolean(true));
      Record.SetField("ZIndex", luna::OwnedValue::Number(3));
      Record.SetField("Transparency", luna::OwnedValue::Number(0.5));
      Record.SetField("Color", luna::OwnedValue::Number(0xFF00FF));
      Record.SetField("Thickness", luna::OwnedValue::Number(1));
      Record.SetField("Filled", luna::OwnedValue::Boolean(false));
      Record.SetField("Rotation", luna::OwnedValue::Number(0));
      Record.Append(luna::OwnedValue::Instance<Small>(Small{}));
      Record.Append(luna::OwnedValue::Instance<Small>(Small{}));
      return Record;
    });
    BoundNs = Measure(kIterations, [&State]() {
      (void)State.Execute("for i = 1, 200000 do local t = build() end");
    });
  }

  double RawNs = 0.0;
  {
    luna::State State;
    luna::BindingRegistry Registry = State.Bindings();
    luna::ClassBuilder<Small> Sprites = Registry.RegisterClass<Small>(
        "Sprite", luna::StableTypeKey("b.Sprite"));
    Sprites.Factory("new", []() { return Small{}; });
    Sprites.Commit();
    RawNs = Measure(kIterations, [&State]() {
      (void)State.Execute("local function build()\n"
                          "  return {Name='Square', Visible=true, ZIndex=3,\n"
                          "          Transparency=0.5, Color=0xFF00FF,\n"
                          "          Thickness=1, Filled=false, Rotation=0,\n"
                          "          Sprite.new(), Sprite.new()}\n"
                          "end\n"
                          "for i = 1, 200000 do local t = build() end");
    });
  }

  Results.push_back(Result{"OwnedValue table, 8 fields + 2 instances", BoundNs,
                           RawNs, 1200.0});
}

void YieldResume() {
  luna::State State;
  luna::BindingRegistry Registry = State.Bindings();
  Registry.RegisterFunction("wait",
                            [](double Seconds) { luna::Suspend(Seconds); });
  const luna::Chunk Loaded = State.Load("wait(0)");
  constexpr int kIterations = 50000;
  const auto Start = Clock::now();
  for (int Index = 0; Index < kIterations; ++Index)
    (void)Loaded.Call();
  const auto Stop = Clock::now();
  const double Total =
      std::chrono::duration<double, std::nano>(Stop - Start).count();
  Results.push_back(
      Result{"task.wait(0) yield + resume", Total / kIterations, 0.0, 5000.0});
}

void Registration() {
  const auto Start = Clock::now();
  {
    luna::State State;
    luna::BindingRegistry Registry = State.Bindings();
    for (int Scope = 0; Scope < 20; ++Scope) {
      luna::NamespaceBuilder Builder =
          Registry.RegisterNamespace("Bench.Scope" + std::to_string(Scope));
      Builder.RegisterConstant("Version", 1.0);
      for (int Member = 0; Member < 12; ++Member) {
        Builder.RegisterFunction("Fn" + std::to_string(Member),
                                 [](double Value) { return Value + 1.0; });
      }
      Builder.Commit();
    }

    luna::ClassBuilder<Node> Nodes = Registry.RegisterClass<Node>(
        "Bench.Node", luna::StableTypeKey("bench.Node"));
    Nodes.Factory("new", []() { return Node{}; });
    for (int Index = 0; Index < 100; ++Index) {
      const std::string Name = "P" + std::to_string(Index);
      Nodes.Property(Name,
                     [Index](const Node &Self) { return Self.Get(Index); });
    }
    Nodes.Commit();
  }
  const auto Stop = Clock::now();
  const double Total =
      std::chrono::duration<double, std::nano>(Stop - Start).count();
  Results.push_back(
      Result{"register 260 functions + 100 properties", Total, 0.0, 25e6});
}

// The host calling a script function it holds, as an event handler would.
void DelegateInvoke() {
  constexpr std::size_t kIterations = 200000;
  luna::State State;
  luna::BindingRegistry Registry = State.Bindings();
  luna::Delegate<double(double)> Handler;
  Registry.RegisterFunction(
      "hold",
      [&Handler](luna::Delegate<double(double)> F) { Handler = std::move(F); });
  (void)State.Execute("hold(function(x) return x + 1 end)");
  double Sum = 0.0;
  const double BoundNs = Measure(kIterations, [&]() {
    for (std::size_t Index = 0; Index < kIterations; ++Index)
      Sum += Handler.Invoke(1.0).ValueOr(0.0);
  });
  if (Sum <= 0.0)
    std::printf("  delegate: no result\n");
  Results.push_back(
      Result{"Delegate::Invoke, host to script", BoundNs, 0.0, 2000.0});
}

// A signal with 16 host handlers, fired from the host.
void SignalFire() {
  constexpr std::size_t kIterations = 100000;
  luna::ScriptSignal Signal("Changed");
  double Total = 0.0;
  for (int Index = 0; Index < 16; ++Index) {
    Signal.Connect([&Total, Index](const luna::ValuePack &Values) {
      Total += Values.At(0).AsNumber() + Index;
    });
  }
  luna::ValuePack Payload;
  Payload.Append(luna::OwnedValue(1.0));
  const double BoundNs = Measure(kIterations, [&]() {
    for (std::size_t Index = 0; Index < kIterations; ++Index)
      Signal.Fire(Payload);
  });
  if (Total <= 0.0)
    std::printf("  signal: no handler ran\n");
  Results.push_back(
      Result{"Signal::Fire, 16 host handlers", BoundNs, 0.0, 5000.0});
}

// A tick with nothing due while 10,000 tasks wait, which a busy host pays
// every frame.
void IdleTick() {
  constexpr std::size_t kIterations = 20000;
  luna::State State;
  luna::BindingRegistry Registry = State.Bindings();
  Registry.RegisterFunction("wait",
                            [](double Seconds) { luna::Suspend(Seconds); });
  for (int Index = 0; Index < 10000; ++Index)
    (void)State.Spawn("wait(1e9)");
  const double BoundNs = Measure(kIterations, [&]() {
    for (std::size_t Index = 0; Index < kIterations; ++Index)
      State.Tick(0.001);
  });
  Results.push_back(
      Result{"Tick, nothing due, 10,000 tasks waiting", BoundNs, 0.0, 50000.0});
}

// task.spawn of a function that returns at once.
void SpawnFinish() {
  constexpr std::size_t kIterations = 100000;
  luna::State State;
  luna::BindingRegistry Registry = State.Bindings();
  (void)luna::RegisterTaskLibrary(Registry, false);
  const double BoundNs = Measure(kIterations, [&State]() {
    (void)State.Execute("local f = function() end\n"
                        "for i = 1, 100000 do task.spawn(f) end");
  });
  Results.push_back(
      Result{"task.spawn, function returns at once", BoundNs, 0.0, 10000.0});
}

void Concurrency() {
  luna::State State;
  luna::BindingRegistry Registry = State.Bindings();
  Registry.RegisterFunction("wait",
                            [](double Seconds) { luna::Suspend(Seconds); });
  for (int Index = 0; Index < 8; ++Index)
    (void)State.Spawn("for i = 1, 4 do wait(0.1) end");

  const std::uint32_t Started = State.PendingTasks();
  for (int Step = 0; Step < 8; ++Step)
    State.Tick(0.2);
  const std::uint32_t Leftover = State.PendingTasks();
  std::printf("  concurrency: %u coroutines pending after spawn, %u after 8 "
              "ticks, 1 host thread\n",
              Started, Leftover);

  Results.push_back(Result{"8 concurrent scripts, 1 thread (0 = pass)",
                           Leftover == 0 && Started == 8 ? 0.0 : 1.0, 0.0,
                           0.0});
}

// The opt-in tools ------------------------------------------------------------
//
// Each pair below runs one workload in a state where a tool was used and then
// switched off (or is attached but idle) and in a plain state. The gate is on
// the difference: a tool that is off must cost nothing on the call path. The
// "on" workloads record what a tool costs while it runs.

constexpr const char *kMethodLoop = "local c = Counter.new()\n"
                                    "for i = 1, 500000 do c:Add(1) end";

luna::State CounterState() {
  luna::State State;
  luna::ClassBuilder<Counter> Counters = State.Bindings().RegisterClass<Counter>(
      "Counter", luna::StableTypeKey("bench.Counter"));
  Counters.Factory("new", []() { return Counter{}; })
      .Method("Add", &Counter::Add);
  (void)Counters.Commit();
  return State;
}

void CallStatisticsOff() {
  constexpr std::size_t kIterations = 500000;
  luna::State Used = CounterState();
  Used.EnableCallStatistics();
  (void)Used.Execute(kMethodLoop);
  Used.DisableCallStatistics();
  const double BoundNs =
      Measure(kIterations, [&Used]() { (void)Used.Execute(kMethodLoop); });
  luna::State Plain = CounterState();
  const double RawNs =
      Measure(kIterations, [&Plain]() { (void)Plain.Execute(kMethodLoop); });
  Results.push_back(Result{"method call, call statistics used then off",
                           BoundNs, RawNs, 10.0});
}

void CallStatisticsOn() {
  constexpr std::size_t kIterations = 500000;
  luna::State Counted = CounterState();
  Counted.EnableCallStatistics();
  const double BoundNs = Measure(
      kIterations, [&Counted]() { (void)Counted.Execute(kMethodLoop); });
  luna::State Plain = CounterState();
  const double RawNs =
      Measure(kIterations, [&Plain]() { (void)Plain.Execute(kMethodLoop); });
  Results.push_back(
      Result{"method call, counted and timed", BoundNs, RawNs, 200.0});
}

// A call and a loop back edge per iteration: three safepoints each.
constexpr const char *kCallLoop = "local function f(x) return x + 1 end\n"
                                  "local t = 0\n"
                                  "for i = 1, 2000000 do t = f(t) end";

void ProfilerOff() {
  constexpr std::size_t kIterations = 2000000;
  luna::State Profiled;
  (void)Profiled.StartProfiler();
  (void)Profiled.Execute(kCallLoop);
  (void)Profiled.StopProfiler();
  const double BoundNs = Measure(
      kIterations, [&Profiled]() { (void)Profiled.Execute(kCallLoop); });
  luna::State Plain;
  const double RawNs =
      Measure(kIterations, [&Plain]() { (void)Plain.Execute(kCallLoop); });
  Results.push_back(Result{"Luau call loop, profiler used then stopped",
                           BoundNs, RawNs, 3.0});
}

void ProfilerOn() {
  constexpr std::size_t kIterations = 2000000;
  luna::State Profiled;
  (void)Profiled.StartProfiler();
  const double BoundNs = Measure(
      kIterations, [&Profiled]() { (void)Profiled.Execute(kCallLoop); });
  (void)Profiled.StopProfiler();
  luna::State Plain;
  const double RawNs =
      Measure(kIterations, [&Plain]() { (void)Plain.Execute(kCallLoop); });
  Results.push_back(
      Result{"Luau call loop, profiler sampling", BoundNs, RawNs, 30.0});
}

void DebuggerIdle() {
  constexpr std::size_t kIterations = 2000000;
  luna::State Debugged;
  luna::Debugger Debug = Debugged.Debug();
  Debug.SetBreakpoint("elsewhere", 1);
  const double BoundNs = Measure(kIterations, [&Debugged]() {
    (void)Debugged.Execute(kCallLoop, "bench");
  });
  luna::State Plain;
  const double RawNs = Measure(
      kIterations, [&Plain]() { (void)Plain.Execute(kCallLoop, "bench"); });
  Results.push_back(Result{"Luau call loop, debugger attached, no break",
                           BoundNs, RawNs, 3.0});
}

// require of a module already loaded, against the cache lookup a script would
// write by hand: hot reloading keeps require as cheap as it was.
void RequireLoaded() {
  constexpr std::size_t kIterations = 500000;
  luna::State State;
  (void)State.SetModuleLoader(
      [](std::string_view) -> std::optional<std::string> {
        return std::string("return {}");
      });
  const double BoundNs = Measure(kIterations, [&State]() {
    (void)State.Execute("local m for i = 1, 500000 do m = require('m') end");
  });
  luna::State Plain;
  const double RawNs = Measure(kIterations, [&Plain]() {
    (void)Plain.Execute(
        "local cache = {m = {}}\n"
        "local function req(name)\n"
        "  if type(name) ~= 'string' then error('bad name') end\n"
        "  local found = cache[name]\n"
        "  if found ~= nil then return found end\n"
        "end\n"
        "local m for i = 1, 500000 do m = req('m') end");
  });
  Results.push_back(
      Result{"require of a loaded module", BoundNs, RawNs, 60.0});
}

// A script awaits a promise, the host resolves it, and the next tick resumes
// the script with the value.
void PromiseRoundTrip() {
  constexpr int kIterations = 50000;
  luna::State State;
  luna::Promise<double> Current;
  State.Bindings().Register("later", [&Current] {
    Current = luna::Promise<double>();
    return Current;
  });
  const luna::Chunk Loaded = State.Load("local v = later()");
  const auto Start = Clock::now();
  for (int Index = 0; Index < kIterations; ++Index) {
    (void)Loaded.Call();
    Current.Resolve(1.0);
    State.Tick(0.0);
  }
  const auto Stop = Clock::now();
  const double Total =
      std::chrono::duration<double, std::nano>(Stop - Start).count();
  Results.push_back(Result{"promise await, resolve and resume",
                           Total / kIterations, 0.0, 20000.0});
}

// Generating definitions for the registration workload's API.
void DefinitionsBuild() {
  luna::State State;
  luna::BindingRegistry Registry = State.Bindings();
  for (int Scope = 0; Scope < 20; ++Scope) {
    luna::NamespaceBuilder Builder =
        Registry.RegisterNamespace("Bench.Scope" + std::to_string(Scope));
    for (int Member = 0; Member < 12; ++Member)
      Builder.RegisterFunction("Fn" + std::to_string(Member),
                               [](double Value) { return Value + 1.0; });
    Builder.Commit();
  }
  luna::ClassBuilder<Node> Nodes = Registry.RegisterClass<Node>(
      "Bench.Node", luna::StableTypeKey("bench.Node"));
  for (int Index = 0; Index < 100; ++Index)
    Nodes.Property("P" + std::to_string(Index),
                   [Index](const Node &Self) { return Self.Get(Index); });
  Nodes.Commit();
  const auto Start = Clock::now();
  const std::string Text = State.Definitions();
  const auto Stop = Clock::now();
  if (Text.empty())
    std::printf("  definitions: nothing generated\n");
  Results.push_back(Result{
      "Definitions(), 240 functions + 100 properties",
      std::chrono::duration<double, std::nano>(Stop - Start).count(), 0.0,
      50e6});
}

void BudgetOff() {
  constexpr std::size_t kIterations = 2000000;
  luna::State Used;
  luna::TaskBudget Budget;
  Budget.Instructions = 1u << 30;
  Budget.MemoryBytes = 1u << 30;
  (void)Used.Execute(kCallLoop, "budgeted", Budget);
  const double BoundNs =
      Measure(kIterations, [&Used]() { (void)Used.Execute(kCallLoop); });
  luna::State Plain;
  const double RawNs =
      Measure(kIterations, [&Plain]() { (void)Plain.Execute(kCallLoop); });
  Results.push_back(Result{"Luau call loop, after a budgeted task ended",
                           BoundNs, RawNs, 3.0});
}

void BudgetOn() {
  constexpr std::size_t kIterations = 2000000;
  luna::State Budgeted;
  luna::TaskBudget Budget;
  Budget.Instructions = 1ull << 40;
  Budget.MemoryBytes = 1u << 30;
  const double BoundNs = Measure(kIterations, [&Budgeted, &Budget]() {
    (void)Budgeted.Execute(kCallLoop, "budgeted", Budget);
  });
  luna::State Plain;
  const double RawNs =
      Measure(kIterations, [&Plain]() { (void)Plain.Execute(kCallLoop); });
  Results.push_back(Result{"Luau call loop, in a task with a budget", BoundNs,
                           RawNs, 30.0});
}

void RequireResolved() {
  constexpr std::size_t kIterations = 500000;
  luna::State State;
  (void)State.SetModuleResolver(luna::MapResolver({{"lib/m", "return {}"}}));
  const double BoundNs = Measure(kIterations, [&State]() {
    (void)State.Execute(
        "local m for i = 1, 500000 do m = require('lib/m') end");
  });
  luna::State Plain;
  const double RawNs = Measure(kIterations, [&Plain]() {
    (void)Plain.Execute(
        "local cache = {['lib/m'] = {}}\n"
        "local function req(name)\n"
        "  if type(name) ~= 'string' then error('bad name') end\n"
        "  local found = cache[name]\n"
        "  if found ~= nil then return found end\n"
        "end\n"
        "local m for i = 1, 500000 do m = req('lib/m') end");
  });
  Results.push_back(Result{"require of a loaded module, through a resolver",
                           BoundNs, RawNs, 300.0});
}

// Returning a handle finds the instance the object already has; returning a
// raw pointer makes a new one each time.
void HandleReturn() {
  constexpr std::size_t kIterations = 500000;
  luna::State State;
  luna::ClassBuilder<Small> Smalls = State.Bindings().RegisterClass<Small>(
      "Small", luna::StableTypeKey("bench.Small"));
  (void)Smalls.Commit();
  static Small Object;
  static luna::Handle<Small> Held(&Object);
  State.Bindings().Register("handle", [] { return Held; });
  State.Bindings().Register("pointer", [] { return &Object; });
  const double BoundNs = Measure(kIterations, [&State]() {
    (void)State.Execute("local h for i = 1, 500000 do h = handle() end");
  });
  const double RawNs = Measure(kIterations, [&State]() {
    (void)State.Execute("local h for i = 1, 500000 do h = pointer() end");
  });
  Results.push_back(Result{"return a handle, against a borrowed pointer",
                           BoundNs, RawNs, 100.0});
}

void SerializeTable() {
  constexpr std::size_t kIterations = 20000;
  luna::State State;
  (void)luna::RegisterSerialization(State.Bindings());
  const double BoundNs = Measure(kIterations, [&State]() {
    (void)State.Execute(
        "local t = {name = 'box', tags = {'a', 'b', 'c'}, size = {x = 1, y = 2}}\n"
        "for i = 1, 40 do t['f' .. i] = i end\n"
        "for i = 1, 20000 do\n"
        "  local u = serialize.decode(serialize.encode(t))\n"
        "end");
  });
  Results.push_back(Result{"serialize.encode + decode, 43-field table",
                           BoundNs, 0.0, 50000.0});
}

void PooledLease() {
  constexpr int kIterations = 200;
  auto Setup = [](luna::State &State) {
    luna::BindingRegistry Registry = State.Bindings();
    for (int Index = 0; Index < 100; ++Index)
      Registry.Register("Fn" + std::to_string(Index),
                        [](double Value) { return Value + 1.0; });
    (void)luna::RegisterTaskLibrary(Registry);
  };
  luna::StatePoolOptions Options;
  Options.Setup = Setup;
  luna::StatePool Pool(Options);
  Pool.Prewarm(1);
  const auto PooledStart = Clock::now();
  for (int Index = 0; Index < kIterations; ++Index) {
    luna::StatePool::Lease Lease = Pool.Acquire();
    (void)Lease->Execute("x = Fn1(1)");
  }
  const auto PooledStop = Clock::now();
  const auto FreshStart = Clock::now();
  for (int Index = 0; Index < kIterations; ++Index) {
    luna::State Fresh;
    Setup(Fresh);
    (void)Fresh.Execute("x = Fn1(1)");
  }
  const auto FreshStop = Clock::now();
  Results.push_back(Result{
      "pooled lease, run, return; against a new state",
      std::chrono::duration<double, std::nano>(PooledStop - PooledStart)
              .count() /
          kIterations,
      std::chrono::duration<double, std::nano>(FreshStop - FreshStart).count() /
          kIterations,
      0.0});
}

void IsolatedGlobals() {
  constexpr std::size_t kIterations = 1000000;
  constexpr const char *kGlobals =
      "for i = 1, 1000000 do counter = (counter or 0) + math.abs(i) end";
  luna::StateOptions Options;
  Options.IsolateGlobals = true;
  luna::State Isolated(Options);
  const double BoundNs =
      Measure(kIterations, [&Isolated]() { (void)Isolated.Execute(kGlobals); });
  luna::State Plain;
  const double RawNs =
      Measure(kIterations, [&Plain]() { (void)Plain.Execute(kGlobals); });
  Results.push_back(Result{"global read and write, isolated globals", BoundNs,
                           RawNs, 20.0});
}
} // namespace

int main(int Argc, char **Argv) {
  std::printf("luna benchmarks (median of %d runs, marginal over pure "
              "Luau)\n",
              kRuns);

  PropertyRead();
  MethodCall();
  VectorAdd();
  OwnedValueTable();
  YieldResume();
  Registration();
  DelegateInvoke();
  SignalFire();
  IdleTick();
  SpawnFinish();
  Concurrency();
  CallStatisticsOff();
  CallStatisticsOn();
  ProfilerOff();
  ProfilerOn();
  DebuggerIdle();
  RequireLoaded();
  PromiseRoundTrip();
  DefinitionsBuild();
  BudgetOff();
  BudgetOn();
  RequireResolved();
  HandleReturn();
  SerializeTable();
  PooledLease();
  IsolatedGlobals();
  const int Failed = Print();

  for (int Index = 1; Index + 1 < Argc; ++Index) {
    if (std::string(Argv[Index]) == "--json" && !WriteJson(Argv[Index + 1])) {
      std::fprintf(stderr, "could not write %s\n", Argv[Index + 1]);
      return 2;
    }
  }
  return Failed == 0 ? 0 : 1;
}
