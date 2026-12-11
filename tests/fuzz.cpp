#include <luna/luna.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *Data,
                                      std::size_t Size) {
  if (Size > 8192)
    return 0;

  const std::string_view Bytes(reinterpret_cast<const char *>(Data), Size);
  luna::SerializeOptions Options;
  Options.MaxDecodeBytes = 8192;
  Options.MaxEncodeBytes = 8192;
  Options.MaxJsonBytes = 8192;
  Options.MaxJsonOutputBytes = 8192;
  Options.MaxJsonElements = 1024;
  Options.MaxDepth = 32;

  try {
    const auto Binary = luna::Deserialize(Bytes, Options);
    if (Binary)
      (void)luna::Serialize(Binary.Value(), Options);

    const auto Json = luna::FromJson(Bytes, Options);
    if (Json)
      (void)luna::ToJson(Json.Value(), false, Options);

    if (Size > 0 && Size <= 256 && (Data[0] & 7) == 0) {
      luna::OwnedValue Nested = luna::OwnedValue::Table();
      for (std::size_t Index = 1; Index < Size && Index < 32; ++Index) {
        luna::OwnedTable Next;
        Next.Fields.push_back(
            {std::to_string(Data[Index]), std::move(Nested)});
        Nested = luna::OwnedValue::FromTable(std::move(Next));
      }
      luna::StateOptions Settings;
      Settings.MaxConversionBytes = 1u << 20;
      Settings.MaxConversionValues = 1024;
      Settings.StrictValueConversion = true;
      luna::State State(Settings);
      if (State.IsReady() && State.Set("fuzzValue", Nested))
        (void)State.Get<luna::OwnedValue>("fuzzValue");
    }
  } catch (...) {
    std::fprintf(stderr, "fuzz input caused a host exception\n");
    std::abort();
  }
  return 0;
}

#ifdef LUNA_FUZZ_STANDALONE
int main() {
  const std::string Seeds[] = {
      "", "null", "[]", "{}", "{\"a\":[1,2,3]}",
      std::string("LS\1\5\0\0", 5), "malformed", "\"\\uD800\""};
  for (const std::string &Seed : Seeds)
    LLVMFuzzerTestOneInput(
        reinterpret_cast<const std::uint8_t *>(Seed.data()), Seed.size());

  std::uint32_t State = 0x41A7C0DEu;
  std::string Bytes(512, '\0');
  for (int Iteration = 0; Iteration < 2048; ++Iteration) {
    State = State * 1664525u + 1013904223u;
    const std::size_t Count = State % (Bytes.size() + 1);
    for (std::size_t Index = 0; Index < Count; ++Index) {
      State = State * 1664525u + 1013904223u;
      Bytes[Index] = static_cast<char>(State >> 24);
    }
    LLVMFuzzerTestOneInput(
        reinterpret_cast<const std::uint8_t *>(Bytes.data()), Count);
  }
  std::printf("2048 deterministic fuzz inputs completed\n");
  return 0;
}
#endif
