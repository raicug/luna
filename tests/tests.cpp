#include <luna/luna.hpp>

#include <Luau/Parser.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <thread>
#include <stdexcept>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace {
// Factories that return a raw pointer hand the script a borrowed instance, so the
// host keeps ownership. The tests park those instances here until exit.
template <class T> T *Keep() {
  static std::vector<std::unique_ptr<T>> Owned;
  Owned.push_back(std::make_unique<T>());
  return Owned.back().get();
}
} // namespace

struct Point {
  double X = 0.0;
  double Y = 0.0;
  int Sets = 0;
  double Tag = 0.0;
  [[nodiscard]] double Sum() const { return X + Y; }
  [[nodiscard]] Point Scaled(double By) const {
    return Point{X * By, Y * By, 0};
  }
  [[nodiscard]] std::string Text() const { return "Point"; }
};

template <>
struct luna::detail::RegisteredClassTrait<Point> : std::true_type {};

struct Bag {
  double Known = 1.0;
  double Dynamic = 0.0;
};

struct Lazy {
  double Value = 1.0;
};

struct Root {
  double Value = 1.0;
  [[nodiscard]] double Doubled() const { return Value * 2.0; }
};

struct Child : Root {
  double Extra = 2.0;
};

struct Side {
  double Pad = 7.0;
};

struct Mixed : Side, Root {};

struct VirtualRoot {
  virtual ~VirtualRoot() = default;
  double Value = 17.0;
};

struct VirtualChild : virtual VirtualRoot {
  double Extra = 5.0;
};

template <>
struct luna::detail::RegisteredClassTrait<VirtualRoot> : std::true_type {};
template <>
struct luna::detail::RegisteredClassTrait<VirtualChild> : std::true_type {};

template <> struct luna::detail::RegisteredClassTrait<Bag> : std::true_type {};
template <> struct luna::detail::RegisteredClassTrait<Lazy> : std::true_type {};
template <> struct luna::detail::RegisteredClassTrait<Root> : std::true_type {};
template <>
struct luna::detail::RegisteredClassTrait<Child> : std::true_type {};
template <> struct luna::detail::RegisteredClassTrait<Side> : std::true_type {};
template <>
struct luna::detail::RegisteredClassTrait<Mixed> : std::true_type {};

// Owns something that cannot be copied.
struct Moved {
  std::unique_ptr<int> Owned;
  double V = 0.0;
  Moved() = default;
  explicit Moved(double In) : Owned(std::make_unique<int>(1)), V(In) {}
  Moved(Moved &&) = default;
  Moved &operator=(Moved &&) = default;
};

struct Holder {
  double W = 1.0;
};

template <>
struct luna::detail::RegisteredClassTrait<Moved> : std::true_type {};
template <>
struct luna::detail::RegisteredClassTrait<Holder> : std::true_type {};

// Opts in through the public name.
struct Plain {
  double V = 4.0;
};
template <> struct luna::RegisteredClassTrait<Plain> : std::true_type {};

// Never registered with any State.
struct Stranger {
  int Value = 3;
};

namespace {
int Failures = 0;
int Cases = 0;

void Check(bool Condition, const std::string &What) {
  ++Cases;
  if (Condition)
    return;
  std::printf("  FAIL  %s\n", What.c_str());
  ++Failures;
}

struct Fixture {
  luna::State State;
  Fixture() = default;
  bool Run(const char *Source, std::string *Error = nullptr) {
    const luna::ExecutionResult Result = State.Execute(Source);
    if (Result.IsSuccess())
      return true;
    if (Error) {
      const luna::ErrorDiagnostic *Diagnostic = Result.Diagnostic();
      *Error = Diagnostic ? Diagnostic->Message() : "";
    }
    return false;
  }
};

void TestFunctions() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  Registry.Register("Add", [](double A, double B) { return A + B; });
  Registry.Register("Nil", []() { return 42; });
  Registry.Register("Nothing", []() {});
  Registry.Register(
      "Pair", [](double A) { return std::pair<double, double>{A, A * 2}; });
  Registry.Register("Greeting",
                    [](std::string Name) { return std::string("hi ") + Name; });
  Registry.Register("Maybe", [](std::optional<double> Value) {
    return Value.value_or(-1.0);
  });
  Check(F.Run("assert(Add(2, 3) == 5)"), "two-argument call");
  Check(F.Run("assert(Nil() == 42)"), "zero-argument call");
  Check(F.Run("local a, b = Pair(4); assert(a == 4 and b == 8)"),
        "pair return");
  Check(F.Run("assert(Greeting('bob') == 'hi bob')"), "string round trip");
  Check(F.Run("assert(Maybe() == -1 and Maybe(3) == 3)"), "optional default");
  std::string Error;
  Check(!F.Run("Add('x', 1)", &Error), "a mistyped argument fails");
  Check(Error.find("argument 1") != std::string::npos,
        "the diagnostic names the argument position");
  Check(Error.find("Add") != std::string::npos,
        "the diagnostic names the symbol");
}

void TestSuspension() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  double Elapsed = 0.0;
  Registry.Register("wait", [&Elapsed](double Seconds) {
    Elapsed += Seconds;
    luna::Suspend(Seconds);
  });
  Check(F.Run("wait(1.5)\nwait(2.0)"), "a chunk suspends and resumes");
  Check(Elapsed == 3.5, "both suspensions ran");
  Check(F.State.PendingTasks() == 0, "no task is left pending");
}

void TestValues() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  std::vector<std::string> Seen;
  Registry.Register("collect", [&Seen](luna::ArgumentPack Args) {
    Seen.clear();
    for (std::size_t Index = 0; Index < Args.Size(); ++Index)
      Seen.emplace_back(
          Args.View(Index).Category() == luna::ValueCategory::Number ? "n"
                                                                     : "s");
  });
  Registry.Register("table3", []() {
    luna::OwnedValue Result = luna::OwnedValue::Table();
    Result.SetField("name", luna::OwnedValue::Text("x"));
    Result.SetField("count", luna::OwnedValue::Number(3));
    Result.Append(luna::OwnedValue::Boolean(true));
    return Result;
  });
  Check(F.Run("collect(1, 'a', 2, 'b')"), "variadic call");
  Check(Seen.size() == 4 && Seen[0] == "n" && Seen[1] == "s",
        "variadic argument categories");

  Check(F.Run("local t = table3()\n"
              "assert(t.name == 'x')\n"
              "assert(t.count == 3)\n"
              "assert(#t == 1 and t[1] == true)"),
        "a built table arrives with fields and items");
}

void TestNamespaces() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::NamespaceBuilder Outer = Registry.RegisterNamespace("Outer");
  Outer.RegisterFunction("Ping", []() { return 7; });
  Outer.RegisterConstant("Answer", 42);
  Outer.RegisterNamespace("Inner").RegisterFunction("Pong", []() { return 8; });
  enum class Level : int { Low = 1, High = 2 };
  luna::EnumBuilder<Level> Levels =
      Outer.RegisterEnum<Level>("Level", luna::StableTypeKey("t.Level"));
  Levels.Value("Low", Level::Low)
      .Value("High", Level::High)
      .Alias("Top", "High");
  Check(Levels.Commit().IsSuccess(), "an enum commits");
  Check(Outer.Commit().IsSuccess(), "a namespace commits");
  Check(F.Run("assert(Outer.Ping() == 7)"), "namespaced function");
  Check(F.Run("assert(Outer.Answer == 42)"), "namespaced constant");
  Check(F.Run("assert(Outer.Inner.Pong() == 8)"), "nested namespace");
  Check(F.Run("assert(Outer.Level.Low == 1 and Outer.Level.Top == 2)"),
        "enum values and aliases");
}

void TestClasses() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Point> Points =
      Registry.RegisterClass<Point>("Point", luna::StableTypeKey("t.Point"));

  Points.Factory("new", [](double X, double Y) { return Point{X, Y, 0}; })
      .Method("Sum", &Point::Sum)
      .Method("Scaled", &Point::Scaled)
      .Property(
          "X", [](const Point &Self) { return Self.X; },
          [](Point &Self, double Value) { Self.X = Value; },
          luna::PropertyPolicy::Notify(
              [](Point &Self, std::string_view) { ++Self.Sets; }))
      .Property("Y", [](const Point &Self) { return Self.Y; })
      .Property("Sets", [](const Point &Self) { return Self.Sets; })
      .Field("Tag", &Point::Tag)
      .Operator(luna::ClassOperator::ToText, &Point::Text)
      .Operator(luna::ClassOperator::Add, [](const Point &A, const Point &B) {
        return Point{A.X + B.X, A.Y + B.Y, 0};
      });

  Check(Points.Commit().IsSuccess(), "a class commits");
  Check(F.Run("local p = Point.new(2, 3)\nassert(p:Sum() == 5)"),
        "factory and method");
  Check(F.Run("local p = Point.new(2, 3)\nassert(p.X == 2 and p.Y == 3)"),
        "readable properties");
  Check(F.Run("local p = Point.new(1, 1)\np.X = 9\nassert(p.X == 9)"),
        "a writable property writes through");
  Check(F.Run("local p = Point.new(1, 2)\nassert(tostring(p) == 'Point')"),
        "a ToText operator becomes __tostring");
  Check(F.Run("local p = Point.new(1, 2)\n"
              "local q = p + Point.new(3, 4)\n"
              "assert(q.X == 4 and q.Y == 6)"),
        "a binary operator");
  Check(F.Run("local p = Point.new(2, 2)\nassert(typeof(p) == 'Point')"),
        "typeof reads the metatable");
  Check(F.Run("local p = Point.new(2, 3)\n"
              "local s = p:Scaled(2)\n"
              "assert(s.X == 4 and s.Y == 6 and typeof(s) == 'Point')"),
        "a method returning a class instance");

  Check(F.Run("local p = Point.new(1, 1)\n"
              "p.X = 2\np.X = 3\n"
              "assert(p.Sets == 2)"),
        "a write hook runs once per successful write");

  Check(F.Run("local p = Point.new(0, 0)\n"
              "p.Tag = 4.5\n"
              "assert(p.Tag == 4.5)"),
        "a field reads and writes straight through");

  std::string Error;
  Check(!F.Run("local p = Point.new(1, 1)\np.nonsense = 1", &Error),
        "writing a name with no binding is refused");
  Check(Error.find("not a writable member") != std::string::npos,
        "the refusal says which kind of write was rejected");
}

void TestOwnership() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Point> Points =
      Registry.RegisterClass<Point>("Point", luna::StableTypeKey("t.Point"));
  Points.Factory("new", [](double X, double Y) { return Point{X, Y, 0}; })
      .Property("X", [](const Point &Self) { return Self.X; });
  Check(Points.Commit().IsSuccess(), "the class commits before publication");
  luna::LifetimeHandle Lifetime;
  Point Borrowed{1.0, 2.0, 0};
  Check(Registry
            .RegisterValue(
                "root", [&Borrowed]() { return &Borrowed; },
                luna::OwnershipPolicy::Borrowed(Lifetime))
            .IsSuccess(),
        "a borrowed instance publishes");

  Check(F.Run("assert(root.X == 1)"), "a borrowed instance is readable");
  Lifetime.Invalidate();
  std::string Error;
  Check(!F.Run("return root.X", &Error), "a dead lifetime refuses access");
  Check(Error.find("no longer available") != std::string::npos,
        "the refusal explains the lifetime");

  luna::ClassBuilder<Root> Roots =
      Registry.RegisterClass<Root>("Root", luna::StableTypeKey("t.Root"));
  Roots.Factory("new", [] { return Keep<Root>(); });
  Roots.Field("Value", &Root::Value);
  Check(Roots.Commit().IsSuccess(), "the base class commits");
  luna::ClassBuilder<Child> Children =
      Registry.RegisterClass<Child>("Child", luna::StableTypeKey("t.Child"));
  Children.Factory("new", [] { return Keep<Child>(); });
  Children.BaseOf<Root>("Root");
  Check(Children.Commit().IsSuccess(), "the derived class commits");

  luna::LifetimeHandle ChildLifetime;
  Check(Registry
            .RegisterValue(
                "derived", []() -> Child * { return Keep<Child>(); },
                luna::OwnershipPolicy::Borrowed(ChildLifetime))
            .IsSuccess(),
        "a borrowed instance of a derived class publishes");
  ChildLifetime.Invalidate();
  Registry.RegisterFunction("TakeRoot",
                            [](Root &Value) { return Value.Value; });
  Check(!F.Run("return TakeRoot(derived)", &Error),
        "a dead lifetime refuses access through a base parameter");
  Check(Error.find("no longer available") != std::string::npos,
        "the base-parameter refusal names the lifetime");

  Registry.RegisterFunction("MakePoint", [] {
    auto Shared = std::make_shared<Point>();
    Shared->X = 7.0;
    return luna::OwnedValue::Instance(Shared);
  });
  Check(F.Run("local p = MakePoint()\n"
              "local junk = {}\n"
              "for i = 1, 20000 do junk[i] = i end\n"
              "junk = nil\n"
              "assert(p.X == 7)"),
        "an OwnedValue instance keeps the object alive for the VM");
}

void TestAliases() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Point> Points =
      Registry.RegisterClass<Point>("Point", luna::StableTypeKey("t.Point"));
  Points.Factory("new", [] { return Keep<Point>(); });
  Points.Property(
      "X", [](const Point &Self) { return Self.X; },
      [](Point &Self, double Value) { Self.X = Value; });
  Check(Points.Commit().IsSuccess(), "the first name commits");

  luna::ClassBuilder<Point> Again =
      Registry.RegisterClass<Point>("Marker", luna::StableTypeKey("t.Marker"));
  Again.Method("Mark", [](Point &Self) { return Self.X * 2.0; });
  Check(Again.Commit().IsSuccess(), "a second name for the same type commits");
  Check(F.Run("local p = Marker.new()\n"
              "p.X = 4\n"
              "assert(p:Mark() == 8)\n"
              "assert(p:IsA('Marker'))\n"
              "assert(p:IsA('Point'))\n"
              "assert(typeof(p) == 'Point')"),
        "an alias shares members and answers IsA under both names");
  Check(F.Run("local p = Point.new()\nassert(p:IsA('Marker'))"),
        "an instance of the first name also matches the alias");
}

void TestExtension() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Bag> Bags =
      Registry.RegisterClass<Bag>("Bag", luna::StableTypeKey("t.Bag"));
  Bags.Factory("new", [] { return Keep<Bag>(); });
  Bags.Field("Known", &Bag::Known);
  Bags.Operator(luna::ClassOperator::ToText,
                [](const Bag &) { return std::string("Bag!"); });
  Bags.Operator(luna::ClassOperator::Add, [](const Bag &A, const Bag &B) {
    return Bag{A.Known + B.Known, 0.0};
  });
  Bags.Operator(luna::ClassOperator::Index, [](const Bag &Self,
                                               luna::OwnedValue Key) {
    return Key.IsString() && Key.AsString() == "dyn" ? Self.Known * 10.0 : 0.0;
  });
  Check(Bags.Commit().IsSuccess(), "a class with operators commits");

  luna::ClassBuilder<Bag> More =
      Registry.RegisterClass<Bag>("Bag", luna::StableTypeKey("t.Bag"));
  More.Method("Doubled", [](Bag &Self) { return Self.Known * 2.0; });
  Check(More.Commit().IsSuccess(), "the same class commits again");

  Check(F.Run("local a = Bag.new()\n"
              "a.Known = 3\n"
              "assert(a:Doubled() == 6)\n"
              "assert(tostring(a) == 'Bag!')\n"
              "assert((a + a).Known == 6)\n"
              "assert(a.dyn == 30)"),
        "a later commit extends a class without dropping its operators");
}

void TestInterrupt() {
  Fixture F;
  F.State.RequestInterrupt("stopped by the host");
  Check(F.State.IsInterruptPending(), "an interrupt is pending");
  const luna::ExecutionResult Result = F.State.Execute("while true do end");
  Check(!Result.IsSuccess(), "a runaway chunk is stopped");
  Check(Result.IsInterrupted(), "the failure is categorised as interrupted");
  F.State.ClearInterrupt();
  Check(!F.State.IsInterruptPending(), "the interrupt clears");
  Check(F.Run("local n = 0\nfor i = 1, 10 do n = n + i end\nassert(n == 55)"),
        "execution resumes after clearing");
}

void TestChunks() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  double Total = 0.0;
  Registry.Register("add", [&Total](double Value) { Total += Value; });
  const luna::Chunk Loaded = F.State.Load("add(3)");
  Check(Loaded.IsValid(), "a chunk compiles");
  Total = 0.0;
  const luna::ExecutionResult First = Loaded.Call();
  const luna::ExecutionResult Second = Loaded.Call();
  Check(First.IsSuccess() && Second.IsSuccess(), "a chunk is re-invocable");
  Check(Total == 6.0, "each invocation ran");

  const luna::Chunk Broken = F.State.Load("add(", "broken");
  Check(!Broken.IsValid(), "a chunk that does not compile is not valid");
  const luna::ExecutionResult Never = Broken.Call();
  Check(!Never.IsSuccess(), "running a chunk that did not compile fails");
  Check(Never.Diagnostic() &&
            Never.Diagnostic()->Category() == luna::ErrorCategory::Compile,
        "the failure is the compile error, not a missing chunk");

  const luna::Chunk Named = F.State.Load("error('boom')", "named");
  Check(Named.Name() == "named", "a chunk keeps the name it was given");
  const luna::ExecutionResult NamedRun = Named.Call();
  Check(NamedRun.Diagnostic() && NamedRun.Diagnostic()->Chunk() == "named" &&
            NamedRun.Diagnostic()->Line() == 1,
        "errors in a named chunk report that name");
}

void TestStateLifetime() {
  luna::Delegate<void(double)> Handler;
  luna::Chunk Loaded;
  {
    luna::State Scoped;
    Scoped.Bindings().RegisterFunction(
        "hold",
        [&Handler](luna::Delegate<void(double)> Given) { Handler = Given; });
    Check(Scoped.Execute("hold(function(Value) end)").IsSuccess(),
          "a script hands a function to the host");
    Check(Handler.IsBound(), "the captured delegate is bound");
    Loaded = Scoped.Load("return 1");
    Check(Loaded.IsValid(), "a chunk is loaded from the scoped state");
  }

  Check(!Handler.IsBound(), "a delegate dies with its state");
  Check(!Handler.Invoke(1.0).IsSuccess(),
        "invoking a delegate after its state is gone fails cleanly");
  Check(!Loaded.Call().IsSuccess(),
        "calling a chunk after its state is gone fails cleanly");
}

void TestReflection() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  Registry.Register("free", []() { return 1; });
  luna::NamespaceBuilder Scope = Registry.RegisterNamespace("Scope");
  Scope.RegisterConstant("One", 1);
  Scope.Commit();
  const luna::SymbolRange Symbols = F.State.Symbols();
  Check(Symbols.Size() >= 3, "the palette has entries");
  bool SawFree = false;
  bool SawConstant = false;
  for (const luna::Symbol &Entry : Symbols) {
    if (Entry.Name() == "free" && Entry.Kind() == luna::SymbolKind::Function)
      SawFree = true;
    if (Entry.Name() == "One" && Entry.Kind() == luna::SymbolKind::Constant)
      SawConstant = true;
  }
  Check(SawFree, "a function appears in the palette");
  Check(SawConstant, "a constant appears in the palette");
  const luna::ReflectionSnapshot Snapshot = F.State.Reflection();
  Check(Snapshot.IsValid() && Snapshot.Size() == Symbols.Size(),
        "a snapshot matches the live palette");
}

void TestValidation() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::NamespaceBuilder Scope = Registry.RegisterNamespace("Dup");
  Scope.RegisterFunction("Twice", []() { return 1; });
  Scope.RegisterFunction("Twice", []() { return 2; });
  const luna::RegistrationResult Committed = Scope.Commit();
  Check(!Committed.IsSuccess(), "a duplicate name in one commit is refused");
  Check(Committed.Diagnostic() != nullptr, "the refusal carries a diagnostic");
  Check(F.Run("assert(Dup == nil)"), "a rejected commit leaves the VM alone");

  enum class Shade : int { Dark = 1 };
  luna::EnumBuilder<Shade> Shades =
      Registry.RegisterEnum<Shade>("Shade", luna::StableTypeKey("t.Shade"));
  Shades.Value("Dark", Shade::Dark).Alias("Night", "Missing");
  const luna::RegistrationResult BadAlias = Shades.Commit();
  Check(!BadAlias.IsSuccess(), "an alias to a missing value is refused");
  Check(BadAlias.Diagnostic() &&
            BadAlias.Diagnostic()->Message().find("not one of its values") !=
                std::string::npos,
        "the refusal names the missing alias target");

  const luna::RegistrationResult Empty =
      Registry.RegisterValue("Nothing", [] { return luna::OwnedValue(); });
  Check(!Empty.IsSuccess(), "a value factory that produces nothing is refused");
  Check(Empty.Diagnostic() && Empty.Diagnostic()->Message().find(
                                  "produced no value") != std::string::npos,
        "the refusal explains the empty publication");

  const luna::RegistrationResult Unregistered =
      Registry.RegisterValue("Unregistered", []() -> Point * {
        static Point Sample;
        return &Sample;
      });
  Check(!Unregistered.IsSuccess(),
        "a value of an unregistered class is refused");
  Check(Unregistered.Diagnostic() && Unregistered.Diagnostic()->Message().find(
                                         "not registered") != std::string::npos,
        "the refusal says the class was never registered");

  Registry.RegisterFunction("NullPoint", []() -> Point * { return nullptr; });
  Check(F.Run("assert(NullPoint() == nil)"),
        "a null pointer return is nil, not a silent arity change");
}

void TestIndexFallback() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Bag> Bags =
      Registry.RegisterClass<Bag>("Bag", luna::StableTypeKey("t.Bag"));

  Bags.Factory("new", []() { return Bag{}; })
      .Property("Known", [](const Bag &Self) { return Self.Known; })
      .Property("Dynamic", [](const Bag &Self) { return Self.Dynamic; })
      .Operator(luna::ClassOperator::Index,
                [](const Bag &Self, luna::OwnedValue Key) {
                  if (Key.IsNumber())
                    return Key.AsNumber() == 1.0 ? Self.Known : 0.0;
                  return Key.IsString() && Key.AsString() == "doubled"
                             ? Self.Known * 2.0
                             : 0.0;
                })
      .Operator(luna::ClassOperator::NewIndex,
                [](Bag &Self, std::string_view Key, double Value) {
                  if (Key == "doubled")
                    Self.Dynamic = Value;
                });

  Check(Bags.Commit().IsSuccess(), "a class with index operators commits");
  std::string Error;
  auto Run = [&](const char *What, const char *Source) {
    Error.clear();
    Check(F.Run(Source, &Error), std::string(What) + ": " + Error);
  };
  Run("an Index operator answers an unbound key",
      "local b = Bag.new()\nassert(b.doubled == 2)");
  Run("a NewIndex operator receives the write",
      "local b = Bag.new()\nb.doubled = 7\nassert(b.Dynamic == 7)");
  Run("a declared property still wins over the fallback",
      "local b = Bag.new()\nassert(b.Known == 1)");

  Run("an Index operator answers a numeric key",
      "local b = Bag.new()\nassert(b[1] == 1 and b[2] == 0)");
}

void TestIteration() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  F.State.Bindings().RegisterFunction("ignore", []() {});
  luna::ClassBuilder<Point> Points =
      Registry.RegisterClass<Point>("Point2", luna::StableTypeKey("t.Point2"));
  Points.Factory("new", [](double X, double Y) { return Point{X, Y, 0}; })
      .Operator(luna::ClassOperator::Iterate,
                [](const Point &Self, double Control) -> luna::OwnedValue {
                  if (Control == 0.0)
                    return luna::OwnedValue::Number(Self.X);
                  if (Control == 1.0)
                    return luna::OwnedValue::Number(Self.Y);
                  return luna::OwnedValue();
                });
  Check(Points.Commit().IsSuccess(),
        "a class with an iterate operator commits");
  std::string Error;
  const bool Ok = F.Run("local p = Point2.new(3, 4)\n"
                        "local Sum, Count = 0, 0\n"
                        "for Index, Value in p do\n"
                        "  Sum = Sum + Value\n"
                        "  Count = Count + 1\n"
                        "  assert(Index == Count)\n"
                        "end\n"
                        "assert(Sum == 7 and Count == 2)",
                        &Error);
  Check(Ok, "a generic for drives the iterate operator: " + Error);
}

void TestScheduler() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  std::vector<std::string> Log;
  Registry.Register(
      "log", [&Log](std::string What) { Log.push_back(std::move(What)); });
  Registry.Register("wait", [](double Seconds) { luna::Suspend(Seconds); });
  const std::uint64_t Task =
      F.State.Spawn("log('a')\nwait(1)\nlog('b')\nwait(1)\nlog('c')");

  Check(Task != 0, "a task starts");
  Check(Log.size() == 1 && Log[0] == "a",
        "a task runs to its first suspension");
  Check(F.State.PendingTasks() == 1, "one task is pending");
  F.State.Tick(0.5);
  Check(Log.size() == 1, "half a delay is not enough");
  F.State.Tick(0.6);
  Check(Log.size() == 2 && Log[1] == "b", "the task resumes when due");
  F.State.Tick(1.0);
  Check(Log.size() == 3 && Log[2] == "c", "the task finishes");
  Check(F.State.PendingTasks() == 0, "nothing is left pending");
  const std::uint64_t Cancelled = F.State.Spawn("wait(10)\nlog('never')");
  Check(Cancelled != 0 && F.State.Cancel(Cancelled), "a task cancels");
  F.State.Tick(100.0);
  Check(Log.size() == 3, "a cancelled task never resumes");
  Check(F.State.PendingTasks() == 0, "a cancelled task is gone");
}

// The scheduler keeps a due-time bound, wait-key counts and an ordered task
// list. Each has to agree with what the tasks are actually doing.
void TestSchedulerBookkeeping() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  std::vector<std::string> Log;
  static int Key = 0;
  Registry.Register(
      "log", [&Log](std::string What) { Log.push_back(std::move(What)); });
  Registry.Register("wait", [](double Seconds) { luna::Suspend(Seconds); });
  Registry.Register("park", [] { luna::WaitForSignal(&Key); });
  Registry.Register("wake", [&F] { F.State.Wake(&Key); });

  const std::uint64_t First = F.State.Spawn("park()\nlog('first')");
  const std::uint64_t Second = F.State.Spawn("park()\nlog('second')");
  const std::uint64_t Third = F.State.Spawn("park()\nlog('third')");
  Check(First && Second && Third && F.State.HasWaiters(&Key),
        "three tasks park on one key");
  Check(F.State.Cancel(Second), "a parked task cancels");
  Check(F.State.HasWaiters(&Key), "the other two still wait");
  F.State.Wake(&Key);
  Check(!F.State.HasWaiters(&Key), "a wake leaves nobody waiting");
  F.State.Tick(0.0);
  Check(Log == std::vector<std::string>{"first", "third"},
        "the woken tasks run, in the order they started");

  const std::uint64_t Lone = F.State.Spawn("park()\nlog('lone')");
  Check(F.State.Cancel(Lone) && !F.State.HasWaiters(&Key),
        "cancelling the only waiter leaves the key free");

  // Enough short tasks that the list is compacted, around a long one.
  Log.clear();
  const std::uint64_t Long = F.State.Spawn("wait(5)\nlog('long')");
  for (int Index = 0; Index < 64; ++Index)
    (void)F.State.Spawn("wait(0.1)");
  F.State.Tick(0.2);
  F.State.Tick(0.0);
  Check(F.State.TaskSlots() < 20,
        "finished tasks are reclaimed: " + std::to_string(F.State.TaskSlots()));
  Check(F.State.Cancel(Long), "a task started before a compaction cancels");
  Check(!F.State.Cancel(Long), "a task does not cancel twice");
  F.State.Tick(10.0);
  Check(Log.empty(), "the cancelled task never ran");

  // An idle tick skips the task list; the clock still moves, so a task
  // becomes due exactly when it should.
  const std::uint64_t Timed = F.State.Spawn("wait(1)\nlog('timed')");
  for (int Step = 0; Step < 9; ++Step)
    F.State.Tick(0.1);
  Check(Timed && Log.empty(), "nine tenths of a second is not enough");
  F.State.Tick(0.11);
  Check(Log == std::vector<std::string>{"timed"}, "the task runs when due");

  // A task woken by an earlier task in the same tick runs in that tick.
  Log.clear();
  (void)F.State.Spawn("wait(1)\nwake()\nlog('waker')");
  (void)F.State.Spawn("park()\nlog('woken')");
  F.State.Tick(1.0);
  Check(Log == std::vector<std::string>{"waker", "woken"},
        "a wake during a tick is picked up by the same tick");
  Check(F.State.PendingTasks() == 0, "nothing is left pending");
}

void TestEnumObjects() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  enum class Colour : int { Red = 1, Green = 2 };
  luna::NamespaceBuilder Scope = Registry.RegisterNamespace("Palette");
  luna::EnumBuilder<Colour> Colours =
      Scope.RegisterEnum<Colour>("Colour", luna::StableTypeKey("t.Colour"));
  Colours.Value("Red", Colour::Red).Value("Green", Colour::Green).AsObjects();
  Check(Colours.Commit().IsSuccess(), "an object enum commits");
  Check(F.Run("local R = Palette.Colour.Red\n"
              "assert(R.Name == 'Red' and R.Value == 1)\n"
              "assert(R.EnumName == 'Palette.Colour')\n"
              "assert(R == Palette.Colour.Red)\n"
              "assert(R ~= Palette.Colour.Green)"),
        "enumerators are interned objects that compare by identity");
}

void TestSuspendFromMetamethod() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Lazy> Lazies =
      Registry.RegisterClass<Lazy>("Lazy", luna::StableTypeKey("t.Lazy"));
  Lazies.Factory("new", []() { return Lazy{}; })
      .Property("Value", [](const Lazy &Self) {
        luna::Suspend(1.0);
        return Self.Value;
      });
  Check(Lazies.Commit().IsSuccess(), "a suspending getter registers");
  std::string Error;
  Check(!F.Run("local l = Lazy.new()\nreturn l.Value", &Error),
        "reading a suspending getter fails instead of crashing");
  std::printf("  metamethod suspend -> %s\n", Error.c_str());
  Check(F.Run("local total = 0\n"
              "for i = 1, 5 do total = total + i end\n"
              "assert(total == 15)"),
        "the state survives the refused yield");
}

void TestContainers() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  Registry.Register("Vec", []() { return std::vector<double>{1.0, 2.0, 3.0}; });
  Registry.Register("Nested", []() {
    return std::vector<std::vector<double>>{{1.0, 2.0}, {3.0}};
  });
  Registry.Register("Map", []() {
    return std::map<std::string, double>{{"a", 1.0}, {"b", 2.0}};
  });
  Registry.Register("MapOfVec", []() {
    return std::map<std::string, std::vector<double>>{{"xs", {1.0, 2.0}}};
  });
  Registry.Register("VecOfPair", []() {
    return std::vector<std::pair<double, double>>{{1.0, 2.0}};
  });
  Registry.Register("Sum", [](std::vector<double> Values) {
    double Total = 0.0;
    for (double V : Values)
      Total += V;
    return Total;
  });
  Registry.Register("Keyed", [](std::map<std::string, double> Table) {
    return Table["a"] + Table["b"];
  });
  Registry.Register(
      "PairIn", [](std::pair<double, double> P) { return P.first + P.second; });
  Registry.Register("TupIn", [](std::tuple<double, double, double> T) {
    return std::get<0>(T) + std::get<1>(T) + std::get<2>(T);
  });
  Registry.Register("OptVec", [](std::optional<std::vector<double>> V) {
    return V ? static_cast<double>(V->size()) : 0.0;
  });
  Check(F.Run("local v = Vec() assert(#v == 3 and v[3] == 3)"),
        "a vector return is an array table");
  Check(F.Run("local n = Nested() assert(#n[1] == 2 and n[2][1] == 3)"),
        "a nested vector is a nested table");
  Check(F.Run("local m = Map() assert(m.a == 1 and m.b == 2)"),
        "a map return is a keyed table");
  Check(F.Run("local m = MapOfVec() assert(#m.xs == 2)"),
        "a map of vectors nests");
  Check(F.Run("local v = VecOfPair() assert(v[1][1] == 1 and v[1][2] == 2)"),
        "a pair nested in a vector becomes a table");
  Check(F.Run("assert(Sum({1,2,3}) == 6)"), "a vector parameter is read");
  Check(F.Run("assert(Keyed({a=2, b=5}) == 7)"), "a map parameter is read");
  Check(F.Run("assert(PairIn({3,4}) == 7)"), "a pair parameter is read");
  Check(F.Run("assert(TupIn({1,2,3}) == 6)"), "a tuple parameter is read");
  Check(F.Run("assert(OptVec({1,2}) == 2 and OptVec() == 0)"),
        "an optional container distinguishes nil from absent");
  Check(!F.Run("return Sum({1, 'x'})"), "a bad element fails conversion");
  Check(!F.Run("return TupIn({1, 2})"), "a short tuple table fails");
  Check(!F.Run("return Keyed('nope')"), "a non-table map argument fails");
  Check(!F.Run("return Sum({1, 'x', 3})"),
        "a bad element fails the whole read");

  Registry.Register("OptVecOut", [] {
    return std::vector<std::optional<double>>{1.0, std::nullopt, 3.0};
  });
  Registry.Register("OptVecIn", [](std::vector<std::optional<double>> Values) {
    return static_cast<double>(Values.size()) +
           (Values.size() > 1 && !Values[1] ? 100.0 : 0.0);
  });
  Check(F.Run("local v = OptVecOut()\n"
              "assert(v[1] == 1 and v[2] == nil and v[3] == 3)"),
        "an absent optional element is a nil slot");
  Check(F.Run("assert(OptVecIn({1, nil, 3}) == 103)"),
        "an optional element is read back with its hole");

  luna::ClassBuilder<Point> Points =
      Registry.RegisterClass<Point>("Point", luna::StableTypeKey("t.Point"));
  Points.Factory("new", [] { return Keep<Point>(); });
  Points.Field("Tag", &Point::Tag);
  Check(Points.Commit().IsSuccess(), "a class for container elements commits");
  Registry.Register("TupClass", [](std::tuple<Point, double> Entry) {
    return std::get<0>(Entry).Tag + std::get<1>(Entry);
  });
  Registry.Register("VecClass", [](std::vector<Point> Items) {
    return static_cast<double>(Items.size());
  });
  Check(
      F.Run("local p = Point.new()\np.Tag = 5\nassert(TupClass({p, 2}) == 7)"),
      "a class element in a tuple is read");
  Check(F.Run("local p = Point.new()\nassert(VecClass({p, p}) == 2)"),
        "a class element in a vector is read");
  std::string Error;
  Check(!F.Run("return TupClass({1, 2})", &Error),
        "a non-instance in a class slot fails");
  Check(Error.find("expected Point") != std::string::npos,
        "the refusal names the element class");
}

void TestLimits() {
  {
    luna::StateOptions Options;
    Options.InstructionBudget = 200000;
    luna::State Limited(Options);
    const luna::ExecutionResult Result =
        Limited.Execute("local n = 0 while true do n = n + 1 end");
    Check(!Result.IsSuccess(), "a runaway loop is stopped");
    Check(Result.IsInterrupted(), "the budget reports an interruption");
    Check(Result.Diagnostic() && Result.Diagnostic()->Message().find(
                                     "budget") != std::string::npos,
          "the diagnostic names the budget");

    Check(Limited.Execute("assert(1 + 1 == 2)").IsSuccess(),
          "the state is usable after the budget tripped");
    Check(Limited
              .Execute("local s = 0 for i = 1, 1000 do s = s + i end "
                       "assert(s == 500500)")
              .IsSuccess(),
          "a loop within the budget still runs");
  }

  {
    luna::StateOptions Options;
    Options.InstructionBudget = 200000;
    luna::State Limited(Options);
    luna::NamespaceBuilder Task = Limited.Bindings().RegisterNamespace("task");
    Task.RegisterFunction("wait",
                          [](double Seconds) { luna::Suspend(Seconds); });
    Task.Commit();
    Check(Limited.Execute("for i = 1, 50 do task.wait(0.01) end").IsSuccess(),
          "a yielding chunk is re-armed each slice");
  }

  {
    luna::StateOptions Options;
    Options.MemoryLimitBytes = 4ull * 1024 * 1024;
    luna::State Limited(Options);
    Check(Limited.IsReady(), "a memory-limited state starts");
    Check(Limited.MemoryUsed() > 0, "memory use is always reported");
    Check(!Limited.Execute("local t = {} for i = 1, 1e7 do t[i] = i end")
               .IsSuccess(),
          "an allocation past the limit fails");
    Check(Limited.Execute("assert(true)").IsSuccess(),
          "the state survives the memory limit");
  }

  {
    luna::StateOptions Options;
    Options.StripUnsafeLibs = true;
    luna::State Stripped(Options);
    Check(Stripped
              .Execute("assert(io == nil and debug == nil and "
                       "package == nil)")
              .IsSuccess(),
          "the unsafe libraries are removed");
    Check(Stripped
              .Execute("assert(type(os.clock) == 'function' and "
                       "type(os.time) == 'function')")
              .IsSuccess(),
          "the clock stays, because os holds nothing unsafe");
    Check(Stripped.Execute("assert(type(string.format) == 'function')")
              .IsSuccess(),
          "the pure libraries remain");
  }

  {
    luna::State Sandboxed;
    Check(Sandboxed.Bindings()
              .Register("Seven", []() { return 7.0; })
              .IsSuccess(),
          "a binding registers before sandboxing");
    Sandboxed.Sandbox();
    Check(Sandboxed.Execute("assert(Seven() == 7)").IsSuccess(),
          "a binding is reachable through a sandboxed global");
    Check(!Sandboxed.Execute("_G.Injected = 1").IsSuccess(),
          "a new global is refused once sandboxed");
  }
}

// Both signal kinds walk their handlers in place during a fire. Changes made
// by a handler must land the way they did when the fire walked a copy.
void TestSignalChangesWhileFiring() {
  {
    luna::Signal<void(int)> Typed;
    std::vector<std::string> Log;
    luna::Connection Second;
    Typed.Connect([&](int Depth) {
      Log.push_back("first");
      Second.Disconnect();
      // Enough connections that a vector would have moved.
      for (int Index = 0; Index < 64; ++Index)
        Typed.Connect([&Log](int) { Log.push_back("late"); });
      if (Depth == 0)
        Typed.Fire(1);
    });
    Second = Typed.Connect([&](int) { Log.push_back("second"); });
    luna::Connection Self;
    Self = Typed.Connect([&](int) {
      Log.push_back("self");
      Self.Disconnect();
    });
    const luna::FireReport Report = Typed.Fire(0);
    // The nested fire sees first, self and the 64 handlers connected before
    // it began; the outer fire then reaches self again, already gone.
    Check(Log.size() == 67 && Log[0] == "first" && Log[1] == "first" &&
              Log[2] == "self" && Log[3] == "late",
          "nested and late handlers run as a copied walk would: " +
              std::to_string(Log.size()));
    Check(std::count(Log.begin(), Log.end(), "second") == 0,
          "a handler disconnected earlier in the fire does not run");
    Check(std::count(Log.begin(), Log.end(), "self") == 1,
          "a self-disconnecting handler runs once");
    Check(Report.Invoked == 1, "the outer fire ran only the first handler");
    Check(Typed.HandlerCount() == 1 + 128,
          "disconnected handlers are removed after the fire: " +
              std::to_string(Typed.HandlerCount()));
    Typed.Clear();
    Typed.Connect([&](int) { Typed.Clear(); });
    Typed.Connect([&Log](int) { Log.push_back("after clear"); });
    Typed.Fire(0);
    Check(Log.back() != "after clear" && Typed.HandlerCount() == 0,
          "clearing during a fire stops the rest and empties the signal");
  }
  {
    luna::ScriptSignal Script("Changed");
    std::vector<std::string> Log;
    luna::ScriptConnection Second;
    Script.Connect([&](const luna::ValuePack &Values) {
      Log.push_back("first");
      Second.Disconnect();
      for (int Index = 0; Index < 64; ++Index)
        Script.Connect(
            [&Log](const luna::ValuePack &) { Log.push_back("late"); });
      if (Values.At(0).AsNumber() == 0.0)
        Script.Fire(1.0);
    });
    Second = Script.Connect(
        [&](const luna::ValuePack &) { Log.push_back("second"); });
    Script.Connect([&](const luna::ValuePack &) { Log.push_back("once"); },
                   true);
    Script.Fire(0.0);
    Check(Log.size() == 67 && Log[1] == "first" && Log[2] == "once",
          "a script signal walks nested fires the same way: " +
              std::to_string(Log.size()));
    Check(std::count(Log.begin(), Log.end(), "once") == 1,
          "a once handler runs once across nested fires");
    Check(std::count(Log.begin(), Log.end(), "second") == 0,
          "a disconnected handler does not run");
    Check(Script.ConnectionCount() == 1 + 128,
          "disconnected and spent handlers are removed after the fire: " +
              std::to_string(Script.ConnectionCount()));
  }
}

void TestSignals() {
  Fixture F;
  luna::Signal<void(double)> Changed;
  Changed.Attach(F.State);
  double Total = 0.0;
  luna::Connection First = Changed.Connect([&Total](double V) { Total += V; });
  Changed.Connect([&Total](double V) { Total += V * 10.0; });
  luna::FireReport Report = Changed.Fire(2.0);
  Check(Report.Invoked == 2, "every handler fires");
  Check(Report.IsClean(), "a clean fire reports no failures");
  Check(Total == 22.0, "each handler received the argument");
  Check(Changed.HandlerCount() == 2, "the handler count is reported");
  First.Disconnect();
  Check(!First.Connected(), "a disconnected handle says so");
  Changed.Fire(1.0);
  Check(Total == 32.0, "a disconnected handler does not fire again");
  Changed.Clear();
  double LastSeen = 0.0;
  Changed.Connect([](double) { throw std::runtime_error("handler failed"); });
  Changed.Connect([&LastSeen](double V) { LastSeen = V; });
  const luna::FireReport Broken = Changed.Fire(5.0);
  Check(Broken.Invoked == 2, "a throwing handler does not stop the others");
  Check(Broken.Failed == 1, "the failure is counted");
  Check(!Broken.FirstError.empty(), "the failure carries a message");
  Check(LastSeen == 5.0, "the handler after the throwing one still ran");
  Changed.Clear();
  int Hits = 0;
  luna::Connection Late;
  Changed.Connect([&Hits](double) { ++Hits; });
  Late = Changed.Connect([&Late, &Hits](double) {
    ++Hits;
    Late.Disconnect();
  });
  Changed.Fire(0.0);
  Check(Hits == 2, "a handler may disconnect itself while firing");
  Check(Changed.HandlerCount() == 1, "the self-disconnect took effect");
  luna::Signal<void(double)> Scripted;
  Scripted.Attach(F.State);
  luna::RegisterSignal(F.State.Bindings(), "Scripted",
                       luna::StableTypeKey("t.Signal"), Scripted);

  Check(F.Run("fired = 0\n"
              "Scripted:Connect(function(Value) fired = fired + Value end)\n"
              "assert(Scripted:GetHandlerCount() == 1)"),
        "a script connects a handler");
  const luna::FireReport ScriptReport = Scripted.Fire(4.0);
  Check(ScriptReport.Invoked == 1, "a script handler fires");
  Check(F.Run("assert(fired == 4)"), "the script handler saw the argument");
  Scripted.Clear();
  const std::uint64_t Handle = F.State.Spawn("resumed = false\n"
                                             "Scripted:Wait()\n"
                                             "resumed = true");
  Check(Handle != 0, "spawning a waiting chunk returns a handle");
  Check(F.Run("assert(resumed == false)"), "the chunk is parked, not finished");
  Scripted.Fire(1.0);
  F.State.Tick(0.0);
  Check(F.Run("assert(resumed == true)"),
        "firing the signal resumes the waiter");

  luna::Signal<void(std::string)> Text;
  std::string Seen;
  Text.Connect([&Seen](std::string Value) { Seen += "[" + Value + "]"; });
  Text.Connect([&Seen](std::string Value) { Seen += "[" + Value + "]"; });
  Text.Fire("abc");
  Check(Seen == "[abc][abc]",
        "a by-value argument reaches every handler intact");
}
// Overloads resolve by arity then by parameter type, instead of replacing.
void TestOverloads() {
  Fixture F;

  F.State.Bindings().RegisterFunction("ByArity",
                                      [](double Value) { return Value + 1.0; });
  F.State.Bindings().RegisterFunction("ByArity",
                                      [](double A, double B) { return A + B; });

  Check(F.Run("assert(ByArity(1) == 2)"), "a one-argument overload resolves");
  Check(F.Run("assert(ByArity(1, 2) == 3)"),
        "a two-argument overload resolves");

  F.State.Bindings().RegisterFunction(
      "ByType", [](double Value) { return std::string("number"); });
  F.State.Bindings().RegisterFunction(
      "ByType", [](bool Value) { return std::string("boolean"); });

  Check(F.Run("assert(ByType(1) == 'number')"), "a number picks the number");
  Check(F.Run("assert(ByType(true) == 'boolean')"),
        "a boolean picks the boolean");

  F.State.Bindings().RegisterFunction("NoArgs", [] { return 1.0; });
  F.State.Bindings().RegisterFunction("NoArgs", [](double A) { return A; });
  F.State.Bindings().RegisterFunction("NoArgs",
                                      [](double A, double B) { return A * B; });

  Check(F.Run("assert(NoArgs() == 1)"), "a zero-argument overload resolves");
  Check(F.Run("assert(NoArgs(4) == 4)"), "the middle overload resolves");
  Check(F.Run("assert(NoArgs(2, 3) == 6)"), "the last overload resolves");

  F.State.Bindings().RegisterFunction("OptionalTail",
                                      [](double A) { return A; });
  F.State.Bindings().RegisterFunction(
      "OptionalTail",
      [](double A, std::optional<double> B) { return A + B.value_or(10.0); });

  Check(F.Run("assert(OptionalTail(1) == 1)"),
        "the exact arity beats an optional tail");
  Check(F.Run("assert(OptionalTail(1, 2) == 3)"),
        "the optional tail takes the second argument");

  std::string Error;
  Check(!F.Run("ByType(1, 2, 3)", &Error), "no overload match is an error");
  Check(Error.find("no overload of 'ByType'") != std::string::npos,
        "the error names the symbol and the arity");

  luna::ClassBuilder<Point> Points = F.State.Bindings().RegisterClass<Point>(
      "Point", luna::StableTypeKey("t.Point"));
  Points.Factory("new", [] { return Keep<Point>(); });
  Points.Field("Tag", &Point::Tag);
  Points.Method("Scale", [](Point &Self) { return Self.Tag; });
  Points.Method("Scale", [](Point &Self, double By) { return Self.Tag * By; });
  Points.Commit();

  Check(F.Run("local p = Point.new()\n"
              "p.Tag = 3\n"
              "assert(p:Scale() == 3)\n"
              "assert(p:Scale(2) == 6)"),
        "a method overload set resolves by arity");

  std::string MethodError;
  Check(!F.Run("local p = Point.new()\nreturn p:Scale('x')", &MethodError),
        "no method overload match is an error");
  Check(MethodError.find("accepts 1 argument") != std::string::npos,
        "a method's receiver is not counted as an argument");

  F.State.Bindings().RegisterFunction(
      "Leak", [](std::map<std::string, double> M) {
        return 1.0 + static_cast<double>(M.size());
      });
  F.State.Bindings().RegisterFunction("Leak", [](luna::ArgumentPack Pack) {
    return static_cast<double>(Pack.Size());
  });
  Check(F.Run("assert(Leak({a='x'}) == 1)"),
        "a rejected table match leaves nothing behind on the stack");

  int ByAritySymbols = 0;
  for (const luna::Symbol &Entry : F.State.Symbols()) {
    if (Entry.QualifiedName() == "ByArity")
      ++ByAritySymbols;
  }
  Check(ByAritySymbols == 1, "an overloaded name appears once in the symbols");

  Check(F.State.Reflection().IsValid(), "reflection survives overloads");
}

void TestDiagnostics() {
  Fixture F;

  const luna::ExecutionResult Failed =
      F.State.Execute("local Value = nil\nreturn Value.Field");
  Check(!Failed.IsSuccess(), "a runtime error fails");
  const luna::ErrorDiagnostic *Report = Failed.Diagnostic();
  Check(Report != nullptr, "the failure carries a diagnostic");
  Check(Report->Category() == luna::ErrorCategory::Runtime,
        "the category is runtime");
  Check(Report->Line() == 2, "the failing line is reported");
  Check(!Report->Chunk().empty(), "the chunk is reported");
  Check(Report->HasLocation(), "the diagnostic knows it has a location");
  Check(Report->Where() == Report->Message(),
        "the location prefix is not repeated");

  const luna::ExecutionResult CompileError = F.State.Execute("return 1 +");
  Check(!CompileError.IsSuccess(), "a compile error fails");
  Check(CompileError.Diagnostic()->Category() == luna::ErrorCategory::Compile,
        "the category is compile");

  F.State.Bindings().RegisterFunction("NeedsNumber",
                                      [](double Value) { return Value; });
  const luna::ExecutionResult ArgumentError =
      F.State.Execute("NeedsNumber('a')");
  Check(!ArgumentError.IsSuccess(), "a bad argument fails");
  Check(ArgumentError.Diagnostic()->Line() == 1,
        "the call site line is reported");
  Check(!ArgumentError.Diagnostic()->Traceback().empty(),
        "a binding error carries a traceback");
  Check(ArgumentError.Diagnostic()->Traceback().find("luna:1") !=
            std::string::npos,
        "the traceback names the chunk and line");
}

void TestDefinitions() {
  Fixture F;

  F.State.Bindings().RegisterFunction("Plain",
                                      [](double Value) { return Value; });
  F.State.Bindings().RegisterFunction(
      "WithOptionals",
      [](double A, std::optional<double> B) { return A + B.value_or(0.0); });
  F.State.Bindings().RegisterFunction("Overloaded", [] { return 1.0; });
  F.State.Bindings().RegisterFunction("Overloaded", [](double A) { return A; });

  luna::ClassBuilder<Point> Points = F.State.Bindings().RegisterClass<Point>(
      "Point", luna::StableTypeKey("t.Point"));
  Points.Factory("new", [] { return Keep<Point>(); });
  Points.Field("Tag", &Point::Tag);
  Points.Method("Sum", &Point::Sum);
  Points.Commit();

  luna::NamespaceBuilder Tools =
      F.State.Bindings().RegisterNamespace("Tools.Text");
  Tools.RegisterFunction(
      "Trim", [](std::string_view Text) { return std::string(Text); });
  Tools.Commit();

  const std::string Body = F.State.Definitions();
  Check(!Body.empty(), "definitions are generated");
  Check(Body.find("declare Plain: (number) -> number") != std::string::npos,
        "a function declares its parameter and return types");
  Check(Body.find("declare WithOptionals: (number, number?) -> number") !=
            std::string::npos,
        "an optional tail is marked optional");
  Check(Body.find("declare Overloaded: (() -> number) & ((number) -> "
                  "number)") != std::string::npos,
        "an overload set is declared as an intersection of its candidates");
  Check(Body.find("declare extern type Point with") != std::string::npos &&
            Body.find("declare Point: {") != std::string::npos,
        "a class becomes an extern type and a table of its static members");
  Check(Body.find("    Tag: number\n") != std::string::npos,
        "a field is declared with its type");
  Check(Body.find("    function Sum(self): number\n") != std::string::npos,
        "a method is declared with self and its return type");
  Check(Body.find("    new: () -> Point?,") != std::string::npos,
        "a factory returning a pointer may return nil");
  Check(Body.find("declare Tools: {\n    Text: {\n        Trim: (string) -> "
                  "string,\n    },\n}") != std::string::npos,
        "a namespace nests inside its parent");
  Check(Body.find("declare Tools: any") == std::string::npos,
        "a name with members is not declared as a value");

  // `declare` is definition-file syntax, so the shape is checked by hand.
  int Depth = 0;
  bool Balanced = true;
  for (const char Character : Body) {
    if (Character == '{')
      ++Depth;
    else if (Character == '}')
      Balanced = Balanced && --Depth >= 0;
  }
  Check(Balanced && Depth == 0, "every brace in the body is closed");

  Check(F.State.Definitions() == Body, "generating twice is stable");
}

// A derived class inherits methods, properties and fields, and answers IsA.
void TestBaseClasses() {
  Fixture F;

  luna::ClassBuilder<Root> Roots = F.State.Bindings().RegisterClass<Root>(
      "Root", luna::StableTypeKey("t.Root"));
  Roots.Factory("new", [] { return Keep<Root>(); });
  Roots.Field("Value", &Root::Value);
  Roots.Method("Doubled", &Root::Doubled);
  Roots.Operator(luna::ClassOperator::Add, [](const Root &A, const Root &B) {
    return Root{A.Value + B.Value};
  });
  Roots.Commit();

  luna::ClassBuilder<Child> Children = F.State.Bindings().RegisterClass<Child>(
      "Child", luna::StableTypeKey("t.Child"));
  Children.Factory("new", [] { return Keep<Child>(); });
  Children.Field("Extra", &Child::Extra);
  Children.BaseOf<Root>("Root");
  Children.Commit();

  Check(F.Run("local c = Child.new()\n"
              "c.Value = 5\n"
              "assert(c.Value == 5)\n"
              "assert(c:Doubled() == 10)\n"
              "assert(c.Extra == 2)\n"
              "assert(c:IsA('Child'))\n"
              "assert(c:IsA('Root'))\n"
              "assert(not c:IsA('Bag'))\n"
              "local r = Root.new()\n"
              "assert(r:IsA('Root'))\n"
              "assert(not r:IsA('Child'))"),
        "a child inherits fields and methods and knows its base");

  Check(F.Run("local c = Child.new()\nc.Value = 3\nc.Extra = 4\n"
              "assert(c.Value == 3 and c.Extra == 4)"),
        "an inherited field and an own field coexist");

  Check(F.Run("local a = Child.new()\n"
              "a.Value = 3\n"
              "local b = Child.new()\n"
              "local c = a + b\n"
              "assert(c.Value == 4)"),
        "an inherited operator applies to the derived class");

  const std::string ChildDefinition = F.State.Definitions();
  const std::size_t ChildBlock =
      ChildDefinition.find("declare extern type Child extends Root with");
  const std::size_t ChildEnd = ChildDefinition.find("end\n", ChildBlock);
  Check(ChildBlock != std::string::npos &&
            ChildDefinition.find("Extra: number", ChildBlock) < ChildEnd &&
            ChildDefinition.find("Doubled", ChildBlock) > ChildEnd,
        "a derived class extends its base and declares only its own members");

  luna::ClassBuilder<Child> Override = F.State.Bindings().RegisterClass<Child>(
      "Child", luna::StableTypeKey("t.Child"));
  Override.Method("Doubled",
                  [](const Child &Self) { return Self.Value * 3.0; });
  Override.BaseOf<Root>("Root");
  Override.Commit();

  Check(F.Run("local c = Child.new()\nc.Value = 2\nassert(c:Doubled() == 6)"),
        "a derived member overrides an inherited one");

  // A base that does not sit at offset zero needs the stored offset applied.
  luna::ClassBuilder<Side> Sides = F.State.Bindings().RegisterClass<Side>(
      "Side", luna::StableTypeKey("t.Side"));
  Sides.Factory("new", [] { return Keep<Side>(); });
  Sides.Field("Pad", &Side::Pad);
  Sides.Commit();

  luna::ClassBuilder<Mixed> Mixeds = F.State.Bindings().RegisterClass<Mixed>(
      "Mixed", luna::StableTypeKey("t.Mixed"));
  Mixeds.Factory("new", [] { return Keep<Mixed>(); });
  Mixeds.BaseOf<Root>("Root");
  Mixeds.Commit();

  F.State.Bindings().RegisterFunction(
      "TakeRoot", [](Root &Instance) { return Instance.Value; });
  Check(F.Run("local m = Mixed.new()\nm.Value = 9\nassert(m:Doubled() == 18)\n"
              "assert(TakeRoot(m) == 9)"),
        "a non-zero base offset is applied when marshalling");

  luna::ClassBuilder<Bag> Orphans = F.State.Bindings().RegisterClass<Bag>(
      "Orphan", luna::StableTypeKey("t.Orphan"));
  Orphans.BaseOf<Bag>("Missing");
  const luna::RegistrationResult Missing = Orphans.Commit();
  Check(!Missing.IsSuccess(), "an unregistered base is rejected");
  Check(Missing.Diagnostic()->Message().find("not registered before it") !=
            std::string::npos,
        "the rejection names the missing base");

  luna::ClassBuilder<Mixed> Mismatched =
      F.State.Bindings().RegisterClass<Mixed>(
          "Mismatch", luna::StableTypeKey("t.Mismatch"));
  Mismatched.BaseOf<Side>("Root");
  const luna::RegistrationResult Wrong = Mismatched.Commit();
  Check(!Wrong.IsSuccess(), "a base of the wrong type is rejected");
  Check(Wrong.Diagnostic()->Message().find("different type") !=
            std::string::npos,
        "the rejection explains the mismatch");
}

// a handler is held past the task that registered it, and the garbage
// collector runs in between. It used to be invoked on the freed coroutine.
void TestHandlerOutlivesTask() {
  Fixture F;
  luna::Delegate<void(double)> Held;
  double Seen = 0.0;
  F.State.Bindings().Register(
      "hold",
      [&Held](luna::Delegate<void(double)> Handler) { Held = Handler; });
  F.State.Bindings().Register("note", [&Seen](double Value) { Seen += Value; });
  F.State.Bindings().Register("wait",
                              [](double Seconds) { luna::Suspend(Seconds); });

  Check(F.Run("hold(function(v) note(v) end)"),
        "a script hands over a handler");
  for (int Round = 0; Round < 8; ++Round)
    F.Run("local t = {} for i = 1, 5000 do t[i] = {} end collectgarbage()");
  const luna::DelegateCallResult Late = Held.Invoke(2.0);
  Check(Late.IsSuccess() && Seen == 2.0,
        "a handler still runs after its task ended and the collector ran");

  // The registering task is parked, not finished: the handler must not run on
  // top of its suspended coroutine.
  (void)F.State.Spawn(
      "hold(function(v) note(v * 10) end) wait(100) note(1000)");
  for (int Round = 0; Round < 3; ++Round)
    F.Run("collectgarbage()");
  const luna::DelegateCallResult Parked = Held.Invoke(1.0);
  Check(Parked.IsSuccess() && Seen == 12.0,
        "a handler runs while the task that registered it is suspended");
  F.State.Tick(101.0);
  Check(Seen == 1012.0 && F.State.PendingTasks() == 0,
        "the suspended task still resumes and finishes intact");

  Check(F.Run("hold(function() error('boom') end)"),
        "an erroring handler registers");
  const luna::DelegateCallResult Failed = Held.Invoke(0.0);
  Check(!Failed.IsSuccess() &&
            Failed.Diagnostic().find("boom") != std::string::npos,
        "a handler error comes back as a diagnostic");
}

// a callable over a class that is not registered must be refused, and a
// class-typed position must never accept an instance of another class.
void TestUnregisteredClassRefused() {
  Fixture F;
  const luna::RegistrationResult Early = F.State.Bindings().RegisterFunction(
      "early", [](Point &Self) { return Self.X; });
  Check(!Early.IsSuccess(), "a function over an unregistered class is refused");
  Check(Early.Diagnostic() && Early.Diagnostic()->Message().find(
                                  "not registered") != std::string::npos,
        "the refusal says the class is not registered");

  const luna::RegistrationResult Nested = F.State.Bindings().RegisterFunction(
      "early_list", [](std::vector<Point> Items) { return Items.size(); });
  Check(!Nested.IsSuccess(), "a class inside a container is refused too");

  luna::ClassBuilder<Bag> Bags = F.State.Bindings().RegisterClass<Bag>(
      "Bag", luna::StableTypeKey("t.rp.Bag"));
  Bags.Factory("new", [] { return Bag{}; });
  Check(Bags.Commit().IsSuccess(), "another class registers on its own");

  luna::NamespaceBuilder Space = F.State.Bindings().RegisterNamespace("ns");
  Space.RegisterFunction("get", [](Point &Self) { return Self.X; });
  luna::ClassBuilder<Point> Points =
      Space.RegisterClass<Point>("Point", luna::StableTypeKey("t.rp.Point"));
  Points.Factory("new", [] { return Point{}; });
  Check(Points.Stage().IsSuccess() && Space.Commit().IsSuccess(),
        "a function and its class register together in one commit");

  Check(F.Run("assert(ns.get(ns.Point.new()) == 0)"),
        "the right class is accepted");
  std::string Message;
  Check(!F.Run("ns.get(Bag.new())", &Message),
        "an instance of another class is refused");
  Check(Message.find("expected") != std::string::npos,
        "the refusal names the class that was expected");

  Check(F.State.Bindings()
            .RegisterFunction("later", [](Point &Self) { return Self.Y; })
            .IsSuccess(),
        "a function registered after its class is accepted");
}

// starting another task from a native callable must not disturb the one
// that is running.
void TestNestedSchedulerEntry() {
  Fixture F;
  int Marked = 0;
  F.State.Bindings().Register("wait",
                              [](double Seconds) { luna::Suspend(Seconds); });
  F.State.Bindings().Register("mark", [&Marked] { Marked += 1; });
  F.State.Bindings().Register("inner", [](luna::ArgumentPack Args) {
    luna::State *Host = luna::StateFromVM(Args.GetVM());
    (void)Host->Spawn(std::string(Args.View(0).AsString()));
  });
  F.State.Bindings().Register("inner_run", [](luna::ArgumentPack Args) {
    luna::State *Host = luna::StateFromVM(Args.GetVM());
    (void)Host->Execute(std::string(Args.View(0).AsString()));
  });

  const std::uint64_t Handle =
      F.State.Spawn("for i = 1, 40 do inner('local a = 1') end\n"
                    "inner_run('local b = 2')\n"
                    "inner('wait(10)')\n"
                    "wait(1)\n"
                    "mark()");
  Check(Handle != 0, "the outer task starts");
  Check(Marked == 0, "wait() after nested spawns still suspends the task");
  F.State.Tick(0.5);
  Check(Marked == 0, "the task is still waiting half way");
  F.State.Tick(0.6);
  Check(Marked == 1, "the task resumes once its time has passed");
  Check(F.State.PendingTasks() == 1, "the nested sleeper is left running");
}

// a chunk that waits carries on from Tick instead of being dropped.
void TestChunkYields() {
  Fixture F;
  int Marked = 0;
  F.State.Bindings().Register("wait",
                              [](double Seconds) { luna::Suspend(Seconds); });
  F.State.Bindings().Register("mark", [&Marked] { Marked += 1; });

  const luna::Chunk Loaded = F.State.Load("wait(0.1) mark()", "waits");
  const luna::ExecutionResult First = Loaded.Call();
  Check(First.IsSuccess(), "a chunk that waits starts");
  Check(Marked == 0 && F.State.PendingTasks() == 1,
        "the chunk is parked, not finished and not dropped");
  F.State.Tick(0.2);
  Check(Marked == 1, "the rest of the chunk runs after the wait");
  Check(F.State.PendingTasks() == 0, "the finished chunk leaves the task list");

  Check(Loaded.Call().IsSuccess(), "the chunk can be called again");
  F.State.Tick(0.2);
  Check(Marked == 2, "each call carries on independently");

  const luna::Chunk Faulty = F.State.Load("error('after')", "faulty");
  Check(!Faulty.Call().IsSuccess(), "an error in a chunk is still reported");
}

// RequestInterrupt stops a loop with no budget configured.
void TestInterruptWithoutBudget() {
  Fixture F;
  auto Running = std::async(std::launch::async, [&F] {
    return F.State.Execute("local n = 0 while true do n = n + 1 end");
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  F.State.RequestInterrupt("stop it");
  if (Running.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
    Check(false, "RequestInterrupt stops a loop with no budget");
    std::printf("\n%d checks, hung\n", Cases);
    std::fflush(stdout);
    std::_Exit(1);
  }

  const luna::ExecutionResult Result = Running.get();
  Check(Result.IsInterrupted(), "the stopped loop reports an interruption");
  Check(Result.Diagnostic() &&
            Result.Diagnostic()->Message().find("stop it") != std::string::npos,
        "the diagnostic carries the reason the host gave");
  F.State.ClearInterrupt();
  Check(F.Run("local n = 0 for i = 1, 10 do n = n + i end assert(n == 55)"),
        "the state runs again after the interrupt is cleared");

  // A loop that only calls out has call safepoints rather than back edges.
  F.State.Bindings().Register("ping", [] {});
  auto Calling = std::async(std::launch::async, [&F] {
    return F.State.Execute("while true do ping() end");
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  F.State.RequestInterrupt("again");
  if (Calling.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
    Check(false, "RequestInterrupt stops a loop that only calls");
    std::fflush(stdout);
    std::_Exit(1);
  }
  Check(Calling.get().IsInterrupted(), "a second interrupt stops the next run");
}

// registration reports a failure instead of throwing, whatever the cause.
void TestRegistrationNeverThrows() {
  {
    luna::State Sandboxed;
    Sandboxed.Sandbox();
    bool Threw = false;
    luna::RegistrationResult Result;
    try {
      Result = Sandboxed.Bindings().RegisterFunction("late", [] {});
    } catch (...) {
      Threw = true;
    }
    Check(!Threw, "registering after Sandbox() does not throw");
    Check(!Result.IsSuccess(), "registering after Sandbox() is refused");
    Check(Result.Diagnostic() && Result.Diagnostic()->Message().find(
                                     "Sandbox") != std::string::npos,
          "the refusal points at Sandbox()");
    Check(Sandboxed.Execute("assert(late == nil)").IsSuccess(),
          "nothing was published, and the state still runs");
  }

  {
    luna::State Baseline;
    luna::StateOptions Options;
    Options.MemoryLimitBytes = Baseline.MemoryUsed() + 150 * 1024;
    luna::State Tight(Options);
    luna::NamespaceBuilder Big = Tight.Bindings().RegisterNamespace("Big");
    for (int Index = 0; Index < 3000; ++Index)
      Big.RegisterFunction("f" + std::to_string(Index),
                           [Index]() { return Index; });
    bool Threw = false;
    luna::RegistrationResult Result;
    try {
      Result = Big.Commit();
    } catch (...) {
      Threw = true;
    }
    Check(!Threw, "running out of memory while registering does not throw");
    Check(!Result.IsSuccess(), "a registration that cannot fit is refused");
    Check(Tight.Execute("assert(Big == nil)").IsSuccess(),
          "a registration that ran out of memory left nothing behind");
  }
}

// a map is read from a copy of each key.
void TestMapNumericKeys() {
  Fixture F;
  std::map<std::string, double> Seen;
  F.State.Bindings().Register(
      "take",
      [&Seen](std::map<std::string, double> In) { Seen = std::move(In); });
  std::string Error;
  Check(F.Run("take({[1] = 2, [2] = 3, name = 4})", &Error),
        "a table with number keys reads as a string-keyed map: " + Error);
  Check(Seen.size() == 3 && Seen["1"] == 2.0 && Seen["2"] == 3.0 &&
            Seen["name"] == 4.0,
        "every entry arrived, number keys as text");
}

// choosing an overload neither coerces nor alters the arguments.
void TestOverloadsAreStrict() {
  Fixture F;
  std::string Which;
  double Exact = 0.0;
  F.State.Bindings().Register("pick",
                              [&Which](std::string) { Which = "string"; });
  F.State.Bindings().Register("pick", [&Which](double) { Which = "number"; });
  Check(F.Run("pick(5)"), "a number reaches the overload that takes a number");
  Check(Which == "number",
        "a number is not coerced into the earlier string overload");
  Check(F.Run("pick('5')"),
        "a string reaches the overload that takes a string");
  Check(Which == "string",
        "a numeric string is not coerced into the number overload");
  Check(!F.Run("pick(true)"), "an argument no overload takes is refused");

  F.State.Bindings().Register(
      "both", [&Which](std::string, double) { Which = "text,number"; });
  F.State.Bindings().Register("both", [&Which, &Exact](double A, std::string) {
    Which = "number,text";
    Exact = A;
  });
  Check(F.Run("both(0.1 + 0.2, 'x')"),
        "a call that the second overload takes runs");
  Check(Which == "number,text", "the first overload turned it down");
  Check(Exact == 0.1 + 0.2,
        "turning an overload down left the argument exactly as it was");
}

// finished tasks are reclaimed even when the host never calls Tick.
void TestFinishedTasksAreReclaimed() {
  Fixture F;
  for (int Round = 0; Round < 3000; ++Round)
    (void)F.State.Execute("local x = 1");
  Check(F.State.PendingTasks() == 0, "nothing is left running");
  Check(F.State.TaskSlots() < 64,
        "the scheduler does not keep an entry for every finished script");

  (void)F.State.Spawn("local x = 1");
  for (int Round = 0; Round < 200; ++Round)
    (void)F.State.Spawn("local x = 1");
  Check(F.State.TaskSlots() < 64, "spawned tasks are reclaimed too");
  Check(F.Run("assert(true)"), "the state runs after reclaiming");
}

// a failure in a task nobody is waiting on reaches the host.
void TestTaskFailuresAreReported() {
  std::vector<luna::TaskFailure> Seen;
  luna::StateOptions Options;
  Options.OnTaskError = [&Seen](const luna::TaskFailure &Failure) {
    Seen.push_back(Failure);
  };
  luna::State State(Options);
  State.Bindings().Register("wait",
                            [](double Seconds) { luna::Suspend(Seconds); });

  const std::uint64_t Handle = State.Spawn("error('boom')");
  Check(Seen.size() == 1 && Seen[0].Task == Handle,
        "a spawned task that fails on its first run is reported");
  Check(Seen.size() == 1 &&
            Seen[0].Error.Message().find("boom") != std::string::npos,
        "the report carries the script's message");

  Check(State.Spawn("this is not valid") == 0,
        "source that does not compile makes no task");
  Check(Seen.size() == 2 && Seen[1].Task == 0 &&
            Seen[1].Error.Category() == luna::ErrorCategory::Compile,
        "the compile error is reported with task 0");

  (void)State.Spawn("wait(1) error('late')");
  State.Tick(0.5);
  Check(Seen.size() == 2,
        "nothing is reported while the task is still waiting");
  State.Tick(0.6);
  Check(Seen.size() == 3 &&
            Seen[2].Error.Message().find("late") != std::string::npos,
        "a task that fails after Tick resumed it is reported");

  (void)State.Spawn("wait(1) error('pumped')");
  Check(State.Execute("wait(2)").IsSuccess(),
        "Execute finishes its own script");
  Check(Seen.size() == 4 &&
            Seen[3].Error.Message().find("pumped") != std::string::npos,
        "a task that Execute pumped on the way is reported");

  luna::StateOptions Throwing;
  Throwing.OnTaskError = [](const luna::TaskFailure &) {
    throw std::runtime_error("handler failed");
  };
  luna::State Careless(Throwing);
  bool Threw = false;
  try {
    (void)Careless.Spawn("error('x')");
  } catch (...) {
    Threw = true;
  }
  Check(!Threw, "a handler that throws does not break the scheduler");
}

// a reference return aliases the host's object, and a value return moves.
void TestReturnsReferencesAndMoves() {
  Fixture F;
  static Holder Global;
  Global.W = 1.0;
  luna::ClassBuilder<Holder> Holders = F.State.Bindings().RegisterClass<Holder>(
      "Holder", luna::StableTypeKey("t.Holder"));
  Holders.Factory("get", []() -> Holder & { return Global; })
      .Property(
          "W", [](const Holder &Self) { return Self.W; },
          [](Holder &Self, double Value) { Self.W = Value; });
  Check(Holders.Commit().IsSuccess(),
        "a class with a reference-returning factory registers");
  Check(F.Run("local h = Holder.get() h.W = 42"),
        "the script writes through the reference");
  Check(Global.W == 42.0, "the write reached the host's object, not a copy");

  luna::ClassBuilder<Moved> Movers = F.State.Bindings().RegisterClass<Moved>(
      "Moved", luna::StableTypeKey("t.Moved"));
  Movers.Factory("new", [](double V) { return Moved(V); })
      .Property("V", [](const Moved &Self) { return Self.V; });
  Check(Movers.Commit().IsSuccess(), "a class that cannot be copied registers");
  Check(F.Run("assert(Moved.new(7).V == 7)"),
        "a class that cannot be copied can be returned by value");
}

// a commit that fails after it started publishing leaves nothing behind.
void TestFailedCommitLeavesNothing() {
  Fixture F;
  const std::size_t Before = F.State.Symbols().Size();

  {
    luna::NamespaceBuilder Space = F.State.Bindings().RegisterNamespace("rb");
    Space.RegisterFunction("keep", []() { return 1; });
    Space.RegisterValue("broken", []() -> Point * { return nullptr; });
    luna::ClassBuilder<Point> Points =
        Space.RegisterClass<Point>("Point", luna::StableTypeKey("t.rb.Point"));
    Points.Factory("new", [] { return Point{}; })
        .Method("Ghost", [](const Point &) { return 1; });
    Check(Points.Stage().IsSuccess(), "the class stages into its namespace");
    const luna::RegistrationResult Failed = Space.Commit();
    Check(!Failed.IsSuccess(), "a commit whose value factory fails is refused");
    Check(F.State.Symbols().Size() == Before, "the symbol list is as it was");
    Check(F.Run("assert(rb == nil)"),
          "the namespace it began creating is gone");
  }

  {
    luna::NamespaceBuilder Space = F.State.Bindings().RegisterNamespace("rb");
    Space.RegisterFunction("keep", []() { return 1; });
    luna::ClassBuilder<Point> Points =
        Space.RegisterClass<Point>("Point", luna::StableTypeKey("t.rb.Point"));
    Points.Factory("new", [] { return Point{}; })
        .Method("Real", [](const Point &) { return 2; });
    Check(Points.Stage().IsSuccess() && Space.Commit().IsSuccess(),
          "the same names register cleanly afterwards");
    Check(F.Run("local p = rb.Point.new()\n"
                "assert(rb.keep() == 1 and p:Real() == 2)\n"
                "assert(p.Ghost == nil)"),
          "nothing from the failed attempt came back");
  }

  // Extending a class that already exists must not keep the failed additions.
  {
    luna::NamespaceBuilder Space = F.State.Bindings().RegisterNamespace("rb");
    Space.RegisterValue("broken", []() -> Point * { return nullptr; });
    luna::ClassBuilder<Point> Points =
        Space.RegisterClass<Point>("Point", luna::StableTypeKey("t.rb.Point"));
    Points.Method("Extra", [](const Point &) { return 3; })
        .Operator(luna::ClassOperator::Length,
                  [](const Point &) { return 9.0; });
    Check(Points.Stage().IsSuccess() && !Space.Commit().IsSuccess(),
          "a failing extension is refused");
    Check(F.Run("local p = rb.Point.new()\n"
                "assert(p.Extra == nil and p:Real() == 2)\n"
                "assert(pcall(function() return #p end) == false)"),
          "the class is as it was before the failed extension");
  }

  // A namespace cannot be built over something that is not a table.
  Check(F.Run("blocked = 5"), "a global is set");
  {
    luna::NamespaceBuilder Space =
        F.State.Bindings().RegisterNamespace("blocked");
    Space.RegisterFunction("inner", []() { return 1; });
    Space.RegisterFunction("sibling", []() { return 2; });
    const luna::RegistrationResult Refused = Space.Commit();
    Check(!Refused.IsSuccess(),
          "a namespace over a non-table global is refused");
    Check(Refused.Diagnostic() && Refused.Diagnostic()->Message().find(
                                      "not a table") != std::string::npos,
          "the refusal says what is in the way");
    Check(F.Run("assert(blocked == 5)"), "the global it ran into is untouched");
  }

  // One name cannot be two kinds of member.
  luna::ClassBuilder<Holder> Clash = F.State.Bindings().RegisterClass<Holder>(
      "Clash", luna::StableTypeKey("t.Clash"));
  Clash.Method("X", [](const Holder &) { return 1; })
      .Property("X", [](const Holder &Self) { return Self.W; });
  const luna::RegistrationResult Mixed = Clash.Commit();
  Check(!Mixed.IsSuccess(),
        "a method and a property with one name are refused");
  Check(Mixed.Diagnostic() &&
            Mixed.Diagnostic()->Message().find(
                "both a method and a property") != std::string::npos,
        "the refusal names the clash");
}

// one name is one C++ type.
void TestNameBelongsToOneType() {
  Fixture F;
  luna::ClassBuilder<Point> First = F.State.Bindings().RegisterClass<Point>(
      "Shared", luna::StableTypeKey("t.s.A"));
  First.Factory("new", [] { return Point{}; });
  Check(First.Commit().IsSuccess(), "the first class registers");

  luna::ClassBuilder<Bag> Other = F.State.Bindings().RegisterClass<Bag>(
      "Shared", luna::StableTypeKey("t.s.B"));
  Other.Factory("new", [] { return Bag{}; });
  const luna::RegistrationResult Merged = Other.Commit();
  Check(!Merged.IsSuccess(),
        "a different type under a registered name is refused");
  Check(Merged.Diagnostic() && Merged.Diagnostic()->Message().find(
                                   "different type") != std::string::npos,
        "the refusal says the name is taken by another type");

  luna::ClassBuilder<Point> Same = F.State.Bindings().RegisterClass<Point>(
      "Shared", luna::StableTypeKey("t.s.A"));
  Same.Method("More", [](const Point &) { return 4; });
  Check(Same.Commit().IsSuccess(), "the same type may extend its own class");
  Check(F.Run("assert(Shared.new():More() == 4)"), "the extension is there");
}

// a chunk that is dropped gives its function back to the state.
void TestChunksAreReleased() {
  Fixture F;
  (void)F.Run("collectgarbage()");
  const std::size_t Base = F.State.MemoryUsed();
  for (int Index = 0; Index < 3000; ++Index) {
    luna::Chunk Loaded = F.State.Load(
        "local a = " + std::to_string(Index) + " return a", "dropped");
    (void)Loaded;
  }
  (void)F.Run("collectgarbage()");
  (void)F.Run("collectgarbage()");
  Check(F.State.MemoryUsed() < Base + 128 * 1024,
        "3000 dropped chunks do not stay in the state");
}

// what a script can reach of the bindings, it cannot rewrite.
void TestBindingsAreLocked() {
  Fixture F;
  static Holder Subject;
  Subject.W = 1.0;
  luna::LifetimeHandle Life;

  luna::ClassBuilder<Holder> Holders = F.State.Bindings().RegisterClass<Holder>(
      "Holder", luna::StableTypeKey("t.lock.Holder"));
  Holders.Factory("pick", []() -> Holder * { return &Subject; })
      .BorrowedFrom(Life)
      .Property(
          "W", [](const Holder &Self) { return Self.W; },
          [](Holder &Self, double Value) { Self.W = Value; });
  Check(Holders.Commit().IsSuccess(), "a class registers");

  Check(
      F.Run(
          "local h = Holder.pick() assert(type(getmetatable(h)) == 'string')"),
      "getmetatable hands back a lock message, not the metatable");
  Check(!F.Run("Holder.pick = nil"), "a script cannot replace a static member");
  Check(!F.Run("Holder.extra = 1"), "a script cannot add to a class table");

  luna::ClassBuilder<Holder> More = F.State.Bindings().RegisterClass<Holder>(
      "Holder", luna::StableTypeKey("t.lock.Holder"));
  More.Method("Twice", [](const Holder &Self) { return Self.W * 2.0; });
  Check(More.Commit().IsSuccess(), "the host can still extend a locked class");
  Check(F.Run("assert(Holder.pick():Twice() == 2)"), "the extension works");
  Check(!F.Run("Holder.pick = nil"),
        "the class is locked again after the commit");

  enum class Hue : int { Red = 1, Green = 2 };
  luna::EnumBuilder<Hue> Hues = F.State.Bindings().RegisterEnum<Hue>(
      "Hue", luna::StableTypeKey("t.lock.Hue"));
  Hues.Value("Red", Hue::Red).Value("Green", Hue::Green).AsObjects();
  Check(Hues.Commit().IsSuccess(), "an enum registers");
  Check(!F.Run("Hue.Red = 5"), "a script cannot replace an enumerator");
  Check(!F.Run("Hue.Red.Value = 9"), "a script cannot edit an enumerator");
  Check(F.Run("assert(Hue.Red.Value == 1)"), "the enumerator is unchanged");

  // Pointers a bound function returns are tied to the class's handle.
  Check(F.Run("kept = Holder.pick() assert(kept.W == 1)"),
        "an instance is returned");
  Life.Invalidate();
  std::string Message;
  Check(!F.Run("return kept.W", &Message),
        "an instance returned by pointer stops working with its handle");
  Check(Message.find("no longer available") != std::string::npos,
        "the failure says the instance is gone");
}

// A request to wait that fails must not linger, and waiting where nothing can
// yield is refused.
void TestSuspensionEdges() {
  Fixture F;
  int Done = 0;
  F.State.Bindings().Register("bad", [] {
    luna::Suspend(5.0);
    throw std::runtime_error("refused");
  });
  F.State.Bindings().Register("ok", [] {});
  F.State.Bindings().Register("done", [&Done] { ++Done; });
  F.State.Bindings().Register("wait",
                              [](double Seconds) { luna::Suspend(Seconds); });
  (void)F.State.Spawn("pcall(bad) ok() done()");
  Check(Done == 1, "a call that asked to wait and then failed does not make "
                   "the next one wait");

  luna::Delegate<void()> Held;
  F.State.Bindings().Register("hold",
                              [&Held](luna::Delegate<void()> H) { Held = H; });
  Check(F.Run("hold(function() wait(1) end)"),
        "a handler that waits registers");
  const luna::DelegateCallResult Waited = Held.Invoke();
  Check(!Waited.IsSuccess() &&
            Waited.Diagnostic().find("cannot wait") != std::string::npos,
        "wait() in a handler the host calls is refused, not silently skipped");
}

void TestSignalWaitValues() {
  Fixture F;
  luna::Signal<void(double, std::string)> Both;
  Both.Attach(F.State);
  luna::RegisterSignal(F.State.Bindings(), "Both",
                       luna::StableTypeKey("t.sw.Both"), Both);

  (void)F.State.Spawn("local n, t = Both:Wait() gotNum = n gotText = t");
  Both.Fire(7.0, "hi");
  F.State.Tick(0.0);
  Check(F.Run("assert(gotNum == 7 and gotText == 'hi')"),
        "Wait returns the values the signal was fired with");

  const luna::ExecutionResult Parked = F.State.Execute("Both:Wait()");
  Check(Parked.IsSuccess() && Parked.IsPending(),
        "Execute says its script is parked, not finished");
  Check(!F.State.Execute("local x = 1").IsPending(),
        "a finished script is not pending");
  Both.Fire(1.0, "x");
  F.State.Tick(0.0);
}

void TestStrictMembers() {
  luna::StateOptions Strict;
  Strict.StrictMembers = true;
  luna::State Careful(Strict);
  luna::State Lenient;
  for (luna::State *Target : {&Careful, &Lenient}) {
    luna::ClassBuilder<Holder> Holders =
        Target->Bindings().RegisterClass<Holder>(
            "Holder", luna::StableTypeKey("t.sm.Holder"));
    Holders.Factory("new", [] { return Holder{}; })
        .Property("W", [](const Holder &Self) { return Self.W; });
    Check(Holders.Commit().IsSuccess(), "a class registers");
  }
  Check(Lenient.Execute("assert(Holder.new().Wdith == nil)").IsSuccess(),
        "an unknown member reads as nil by default");
  std::string Message;
  const luna::ExecutionResult Result =
      Careful.Execute("return Holder.new().Wdith");
  Check(!Result.IsSuccess(),
        "an unknown member is an error when members are strict");
  Check(Result.Diagnostic() &&
            Result.Diagnostic()->Message().find("not a valid member of") !=
                std::string::npos,
        "the error names the member and the class");
  Check(Careful.Execute("assert(Holder.new().W == 1)").IsSuccess(),
        "a real member still reads");
}

void TestValuesRoundTrip() {
  Fixture F;
  luna::OwnedValue Seen;
  F.State.Bindings().Register(
      "inspect", [&Seen](luna::ArgumentPack Args) { Seen = Args.At(0); });
  Check(F.Run("inspect({10, nil, 30, extra = 'e', [7] = 'seven'})"),
        "a table is passed");
  const luna::OwnedTable *Table = Seen.AsTable();
  Check(Table && Table->Items.size() == 3 &&
            Table->Items[0].AsNumber() == 10.0 && Table->Items[1].IsNil() &&
            Table->Items[2].AsNumber() == 30.0,
        "a sequence keeps its positions, a hole included");
  bool Extra = false;
  bool Seven = false;
  if (Table) {
    for (const luna::OwnedTable::Entry &Field : Table->Fields)
      Extra = Extra || (Field.Key == "extra" && Field.Value.AsString() == "e");
    for (const luna::OwnedTable::KeyedEntry &Field : Table->Keys)
      Seven = Seven || (Field.Key.IsNumber() &&
                         Field.Key.AsNumber() == 7.0 &&
                         Field.Value.AsString() == "seven");
  }
  Check(Extra && Seven,
        "a named field and a number outside the sequence both survive");

  luna::ClassBuilder<Holder> Holders = F.State.Bindings().RegisterClass<Holder>(
      "Holder", luna::StableTypeKey("t.rt.Holder"));
  Holders.Factory("make", [] { return std::make_shared<Holder>(); });
  Check(Holders.Commit().IsSuccess(),
        "a class with a shared factory registers");
  Check(F.Run("inspect(Holder.make())"), "an instance is passed");
  Check(Seen.IsInstance() && Seen.AsInstance()->Object != nullptr,
        "a shared instance comes back as an instance, not nil");

  const luna::Chunk Loaded = F.State.Load("return ...", "args");
  luna::ValuePack Arguments;
  Arguments.Append(luna::OwnedValue::Instance<Stranger>(Stranger{}));
  bool Threw = false;
  luna::ExecutionResult Result;
  try {
    Result = Loaded.Call(Arguments);
  } catch (...) {
    Threw = true;
  }
  Check(!Threw, "an argument that cannot be passed does not throw");
  Check(!Result.IsSuccess() && Result.Diagnostic() &&
            Result.Diagnostic()->Message().find("not registered") !=
                std::string::npos,
        "it is refused, saying the class is not registered");
}

void TestNumbersAtTheEdge() {
  Fixture F;
  F.State.Bindings().Register("Signed", [](std::int64_t) { return 1.0; });
  F.State.Bindings().Register("Unsigned", [](std::uint64_t) { return 1.0; });
  Check(F.Run("Signed(2^53)"), "2^53 is a 64-bit integer");
  Check(F.Run("Signed(-(2^63))"), "the lowest 64-bit integer is accepted");
  Check(!F.Run("Signed(2^63)"), "2^63 is one past the highest and is refused");
  Check(!F.Run("Signed(0/0)"), "nan is refused");
  Check(F.Run("Unsigned(2^63)"), "2^63 fits an unsigned 64-bit integer");
  Check(!F.Run("Unsigned(2^64)"), "2^64 does not");
  Check(!F.Run("Unsigned(-1)"), "a negative number does not");
}

void TestStateMovesAndGoes() {
  luna::State A;
  luna::BindingRegistry Registry = A.Bindings();
  luna::Signal<void()> Sig;
  Sig.Attach(A);
  luna::RegisterSignal(Registry, "Moved", luna::StableTypeKey("t.mv.Sig"), Sig);

  luna::State B = std::move(A);
  Check(Registry.RegisterFunction("afterMove", [] { return 5.0; }).IsSuccess(),
        "a registry taken before a move still registers");
  Check(B.Execute("assert(afterMove() == 5)").IsSuccess(),
        "the moved state has it");
  Check(Registry.Owner() == &B,
        "the registry follows the state it was taken from");
  (void)B.Spawn("Moved:Wait() resumedAfterMove = true");
  Sig.Fire();
  B.Tick(0.0);
  Check(B.Execute("assert(resumedAfterMove == true)").IsSuccess(),
        "a signal attached before the move still wakes its waiters");

  luna::BindingRegistry Stale;
  luna::Signal<void()> Orphan;
  {
    luna::State Temporary;
    Stale = Temporary.Bindings();
    Orphan.Attach(Temporary);
  }
  const luna::RegistrationResult Gone = Stale.RegisterFunction("x", [] {});
  Check(!Gone.IsSuccess(), "a registry whose state is gone refuses");
  Check(Stale.Owner() == nullptr, "and no longer names an owner");
  Orphan.Fire();
  Check(Orphan.AttachedState() == nullptr,
        "a signal whose state is gone fires safely");
}

void TestSymbolsAreSafeToRead() {
  Fixture F;
  std::atomic<bool> Stop{false};
  std::atomic<std::size_t> Largest{0};
  std::thread Reader([&] {
    while (!Stop.load()) {
      const std::size_t Seen = F.State.Symbols().Size();
      std::size_t Known = Largest.load();
      while (Seen > Known && !Largest.compare_exchange_weak(Known, Seen)) {
      }
    }
  });
  luna::NamespaceBuilder Many = F.State.Bindings().RegisterNamespace("Many");
  for (int Index = 0; Index < 600; ++Index)
    Many.RegisterFunction("f" + std::to_string(Index),
                          [Index] { return Index; });
  Check(Many.Commit().IsSuccess(),
        "many functions register while another thread reads");
  Stop.store(true);
  Reader.join();
  Check(F.State.Symbols().Size() >= 600, "every symbol is listed");
}

void TestDiagnosticsAndDefinitions() {
  Fixture F;
  const luna::ExecutionResult Failed =
      F.State.Execute("local function f()\n  error('inside')\nend\nf()");
  Check(!Failed.IsSuccess() && Failed.Diagnostic() &&
            Failed.Diagnostic()->Traceback().find("luna:2") !=
                std::string::npos,
        "a script's own error carries a traceback naming the line it was "
        "raised on");

  luna::NamespaceBuilder Words = F.State.Bindings().RegisterNamespace("Words");
  Words.RegisterFunction("end", [](double Value) { return Value; });
  Check(Words.Commit().IsSuccess(),
        "a function named like a keyword registers");
  F.State.Bindings().RegisterFunction("repeat",
                                      [](double Value) { return Value; });
  const std::string Body = F.State.Definitions();
  Check(Body.find("[\"end\"]: (number) -> number") != std::string::npos,
        "a keyword member is quoted in a table type");
  Check(Body.find("declare repeat") == std::string::npos,
        "a global named like a keyword is not declared");
}

// The task entry points report running out of memory instead of throwing.
void TestOutOfMemoryAtTaskCreation() {
  luna::State Baseline;
  luna::StateOptions Options;
  Options.MemoryLimitBytes = Baseline.MemoryUsed() + 96 * 1024;
  luna::State Tight(Options);
  (void)Tight.Execute("keep = {} for i = 1, 1e6 do keep[i] = {} end");

  bool Threw = false;
  int Refused = 0;
  try {
    for (int Round = 0; Round < 30; ++Round) {
      if (!Tight.Execute("local x = 1").IsSuccess())
        ++Refused;
      if (Tight.Spawn("local x = 1") == 0)
        ++Refused;
      luna::Chunk Loaded = Tight.Load("local x = 1", "tight");
      if (!Loaded.IsValid())
        ++Refused;
      else if (!Loaded.Call().IsSuccess())
        ++Refused;
    }
  } catch (...) {
    Threw = true;
  }
  Check(!Threw, "Execute, Spawn and Load do not throw when memory runs out");
  Check(Refused > 0, "running out of memory is reported to the caller");
}

void TestTaskLibrary() {
  std::vector<luna::TaskFailure> Failures;
  luna::StateOptions Options;
  Options.OnTaskError = [&Failures](const luna::TaskFailure &Failure) {
    Failures.push_back(Failure);
  };
  luna::State State(Options);
  luna::BindingRegistry Registry = State.Bindings();
  Check(luna::RegisterTaskLibrary(Registry).IsSuccess(),
        "the task library registers");

  // A coroutine the script made keeps waiting after its caller moved on.
  (void)State.Spawn("local co = coroutine.wrap(function()\n"
                    "  task.wait(1)\n"
                    "  inner = true\n"
                    "end)\n"
                    "co()\n"
                    "outer = true");
  Check(State.Execute("assert(outer == true and inner == nil)").IsSuccess(),
        "the caller carries on past a coroutine that waits");
  State.Tick(1.1);
  Check(State.Execute("assert(inner == true)").IsSuccess(),
        "the scheduler resumes a coroutine the script made");

  (void)State.Spawn("elapsed = task.wait(0.5)");
  State.Tick(0.6);
  Check(State.Execute("assert(elapsed >= 0.5 and elapsed < 0.7)").IsSuccess(),
        "task.wait returns the seconds that passed");

  Check(State
            .Execute("task.spawn(function(a, b) sum = a + b end, 2, 3)\n"
                     "assert(sum == 5)")
            .IsSuccess(),
        "task.spawn runs now and passes its arguments");
  Check(State.Execute("task.spawn(function() task.wait(1) late = true end)")
                .IsSuccess() &&
            State.PendingTasks() == 1,
        "a spawned function can wait");
  State.Tick(1.1);
  Check(State.Execute("assert(late == true)").IsSuccess(),
        "it finishes when its time comes");

  Check(State
            .Execute("task.defer(function() deferred = true end)\n"
                     "assert(deferred == nil)")
            .IsSuccess(),
        "task.defer does not run at once");
  State.Tick(0.0);
  Check(State.Execute("assert(deferred == true)").IsSuccess(),
        "it runs on the next tick");

  Check(
      State
          .Execute("task.delay(2, function() delayed = true end)\n"
                   "local h = task.delay(1, function() cancelled = true end)\n"
                   "task.cancel(h)")
          .IsSuccess(),
      "task.delay and task.cancel run");
  State.Tick(1.5);
  Check(
      State.Execute("assert(delayed == nil and cancelled == nil)").IsSuccess(),
      "nothing fires early, and a cancelled task never fires");
  State.Tick(1.0);
  Check(
      State.Execute("assert(delayed == true and cancelled == nil)").IsSuccess(),
      "the delay fires at its time");

  Failures.clear();
  Check(State.Execute("task.spawn(function() error('boom') end)").IsSuccess(),
        "a spawned function that fails does not fail its spawner");
  Check(Failures.size() == 1 &&
            Failures[0].Error.Message().find("boom") != std::string::npos,
        "its failure goes to OnTaskError");
  Check(!State.Execute("task.spawn(5)").IsSuccess(),
        "task.spawn refuses something that is not a function");
  Check(State.Execute("wait(0.1) aliased = true").IsSuccess(),
        "the global wait is there too");

  luna::Delegate<void(double)> Held;
  Registry.Register("hold", [&Held](luna::Delegate<void(double)> Handler) {
    Held = Handler;
  });
  Check(State.Execute("hold(function(v) task.wait(1) heldGot = v end)")
            .IsSuccess(),
        "a handler that waits registers");
  Check(Held.Spawn(7.0) != 0, "a delegate can start its function as a task");
  State.Tick(1.1);
  Check(State.Execute("assert(heldGot == 7)").IsSuccess(),
        "that task waited and finished, with its argument");
  (void)Held.SpawnAfter(2.0, 8.0);
  State.Tick(1.0);
  Check(State.Execute("assert(heldGot == 7)").IsSuccess(),
        "a delayed spawn waits");
  State.Tick(1.1);
  Check(State.Execute("assert(heldGot == 7)").IsSuccess(),
        "and then runs its function, which waits one more second");
  State.Tick(1.1);
  Check(State.Execute("assert(heldGot == 8)").IsSuccess(), "which finishes");
}

void TestWakeFromAnotherThread() {
  Fixture F;
  static int Key = 0;
  F.State.Bindings().Register("park", [] { luna::WaitForSignal(&Key); });
  (void)F.State.Spawn("got = park()");
  Check(F.State.HasWaiters(&Key), "a script is parked");
  Check(F.Run("assert(got == nil)"), "it is still parked");

  std::thread Worker([&F] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    F.State.PostWake(&Key, [](void *VM) {
      lua_pushnumber(static_cast<lua_State *>(VM), 5.0);
      return 1;
    });
  });
  Worker.join();
  F.State.Tick(0.0);
  Check(F.Run("assert(got == 5)"),
        "a wake posted from another thread resumes the script with its values");
}

void TestChunkReturnedToScript() {
  Fixture F;
  luna::State *Host = &F.State;
  Check(luna::RegisterTaskLibrary(F.State.Bindings()).IsSuccess(),
        "the task library registers");
  F.State.Bindings().Register("load", [Host](std::string Source) {
    luna::Chunk Loaded = Host->Load(Source, "loaded");
    if (!Loaded.IsValid())
      throw std::runtime_error(Loaded.Diagnostic()->Message());
    return Loaded;
  });

  Check(F.Run("local f = load('return 1 + 1') assert(type(f) == 'function')\n"
              "assert(f() == 2)"),
        "a returned chunk is a function the script can call");
  Check(F.Run("local f = load('local a, b = ... return a * b') assert(f(6, 7) "
              "== 42)"),
        "it takes arguments and returns values");
  std::string Message;
  Check(!F.Run("load('x = = 1')", &Message),
        "a chunk that does not compile throws");
  Check(Message.find("loaded") != std::string::npos,
        "the error names the chunk and carries the compile error");

  (void)F.State.Spawn("load('task.wait(0.5) loadedDone = true')()");
  Check(F.Run("assert(loadedDone == nil)"),
        "the loaded function waits in the caller's task");
  F.State.Tick(0.6);
  Check(F.Run("assert(loadedDone == true)"), "and finishes after the wait");

  luna::Chunk Broken = F.State.Load("x = = 1", "broken");
  Check(!Broken.IsValid() && Broken.Diagnostic() &&
            Broken.Diagnostic()->Category() == luna::ErrorCategory::Compile,
        "a chunk that did not compile reports its diagnostic");
  Check(F.State.Load("return 1", "fine").Diagnostic() == nullptr,
        "a chunk that compiled has none");
}

void TestEnumeratorTypes() {
  Fixture F;
  enum class Hue : int { Red = 1, Green = 2 };
  luna::EnumBuilder<Hue> Hues = F.State.Bindings().RegisterEnum<Hue>(
      "Hue", luna::StableTypeKey("t.et.Hue"));
  Hues.Value("Red", Hue::Red).Value("Green", Hue::Green).AsObjects();
  Check(Hues.Commit().IsSuccess(), "an enum registers");
  Check(F.Run("assert(typeof(Hue.Red) == 'EnumItem')"),
        "an enumerator reports EnumItem");
  Check(F.Run("assert(tostring(Hue.Green) == 'Hue.Green')"),
        "an enumerator prints as its enum and name");
  Check(F.Run("assert(Hue.Red == Hue.Red and Hue.Red ~= Hue.Green)"),
        "enumerators still compare by identity");
  Check(F.Run("assert(type(getmetatable(Hue.Red)) == 'string')"),
        "their metatable is locked");
  Check(!F.Run("Hue.Red.Value = 3"), "and they are still read-only");
}

void TestPublicClassTrait() {
  Fixture F;
  luna::ClassBuilder<Plain> Plains = F.State.Bindings().RegisterClass<Plain>(
      "Plain", luna::StableTypeKey("t.pt.Plain"));
  Plains.Factory("new", [] { return Plain{}; })
      .Property("V", [](const Plain &Self) { return Self.V; });
  Check(Plains.Commit().IsSuccess(),
        "a class that opted in through luna::RegisteredClassTrait registers");
  F.State.Bindings().Register("take", [](const Plain &Self) { return Self.V; });
  Check(F.Run("assert(take(Plain.new()) == 4 and Plain.new().V == 4)"),
        "it works as a parameter and a return");
}

void TestScriptSignals() {
  std::vector<luna::TaskFailure> Failures;
  luna::StateOptions Options;
  Options.OnTaskError = [&Failures](const luna::TaskFailure &Failure) {
    Failures.push_back(Failure);
  };
  luna::State State(Options);
  luna::BindingRegistry Registry = State.Bindings();
  Check(luna::RegisterTaskLibrary(Registry).IsSuccess(),
        "the task library registers");
  luna::ScriptSignalNames Names;
  Names.SignalType = "Event";
  Check(luna::RegisterScriptSignals(Registry, Names).IsSuccess(),
        "the script signal classes register");

  luna::ScriptSignal Changed("Changed");
  Check(Registry.RegisterValue("Changed", [Changed] { return Changed; })
            .IsSuccess(),
        "a signal is handed to scripts by value");

  Check(State
            .Execute("got = {}\n"
                     "conn = Changed:Connect(function(a, b)\n"
                     "  got[#got + 1] = a .. b\n"
                     "end)\n"
                     "assert(conn.Connected == true)\n"
                     "assert(typeof(conn) == 'Connection')\n"
                     "assert(typeof(Changed) == 'Event')\n"
                     "assert(Changed.ConnectionCount == 1 and Changed.Name == "
                     "'Changed')")
            .IsSuccess(),
        "a script connects and gets a connection object");
  Changed.Fire("x", "y");
  Check(State.Execute("assert(got[1] == 'xy')").IsSuccess(),
        "a handler receives what the host fired");
  Check(State.Execute("conn:Disconnect() assert(conn.Connected == false)")
            .IsSuccess(),
        "a connection disconnects");
  Changed.Fire("p", "q");
  Check(State.Execute("assert(#got == 1 and Changed.ConnectionCount == 0)")
            .IsSuccess(),
        "a disconnected handler does not run again");

  Check(State
            .Execute("once = 0\n"
                     "Changed:Once(function() once = once + 1 end)")
            .IsSuccess(),
        "a script connects with Once");
  Changed.Fire();
  Changed.Fire();
  Check(State.Execute("assert(once == 1)").IsSuccess(),
        "a Once handler runs once");

  (void)State.Spawn("local a, b = Changed:Wait() waited = a + b");
  Changed.Fire(3.0, 4.0);
  State.Tick(0.0);
  Check(State.Execute("assert(waited == 7)").IsSuccess(),
        "Wait returns the values fired, with no Attach call");

  Check(State
            .Execute("Changed:Connect(function(v)\n"
                     "  task.wait(1)\n"
                     "  late = v\n"
                     "end)")
            .IsSuccess(),
        "a handler that waits connects");
  Changed.Fire(9.0);
  Check(State.Execute("assert(late == nil)").IsSuccess(), "it is parked");
  State.Tick(1.1);
  Check(State.Execute("assert(late == 9)").IsSuccess(),
        "a signal handler runs as a task, so it can wait");

  int HostCalls = 0;
  const luna::ScriptConnection Hosted =
      Changed.Connect([&HostCalls](const luna::ValuePack &Payload) {
        HostCalls += static_cast<int>(Payload.Size());
      });
  Check(State.Execute("Changed:Fire(1, 2, 3)").IsSuccess() && HostCalls == 3,
        "a script can fire a signal, and a host handler hears it");
  Hosted.Disconnect();
  Check(!Hosted.Connected(), "a host connection disconnects");

  Check(
      State
          .Execute(
              "local s = Signal.new('mine')\n"
              "local n = 0\n"
              "s:Connect(function() n = n + 1 end)\n"
              "s:Fire() s:Fire()\n"
              "assert(n == 2 and s.Name == 'mine' and s.ConnectionCount == 1)\n"
              "s:DisconnectAll()\n"
              "assert(s.ConnectionCount == 0)\n"
              "assert(tostring(s) == 'Event mine')")
          .IsSuccess(),
      "a script makes its own signal");
  Check(State.Execute("assert(Changed == Changed and Changed ~= Signal.new())")
            .IsSuccess(),
        "signals compare by identity");

  Failures.clear();
  Check(State
            .Execute("Signal.new():Connect(function() error('bad') end)\n"
                     "local s = Signal.new() s:Connect(function() error('bad') "
                     "end) s:Fire()")
            .IsSuccess(),
        "a handler that fails does not fail the fire");
  Check(Failures.size() == 1 &&
            Failures[0].Error.Message().find("bad") != std::string::npos,
        "its failure goes to OnTaskError");

  luna::Signal<void(double)> Typed;
  Typed.Attach(State);
  luna::RegisterSignal(Registry, "Typed", luna::StableTypeKey("t.ss.Typed"),
                       Typed);
  Check(
      State.Execute("Typed:Connect(function(v) task.wait(1) typedLate = v end)")
          .IsSuccess(),
      "a typed signal connects a handler that waits");
  Typed.Fire(2.0);
  State.Tick(1.1);
  Check(State.Execute("assert(typedLate == 2)").IsSuccess(),
        "a typed signal's script handler runs as a task too");
}

void TestInspectingValues() {
  Fixture F;
  luna::OwnedValue Seen;
  F.State.Bindings().Register(
      "inspect", [&Seen](luna::ArgumentPack Args) { Seen = Args.At(0); });
  luna::ClassBuilder<Holder> Holders = F.State.Bindings().RegisterClass<Holder>(
      "Holder", luna::StableTypeKey("t.iv.Holder"));
  Holders.Factory("new", [] { return Holder{}; })
      .Operator(luna::ClassOperator::ToText,
                [](const Holder &) { return std::string("holder!"); });
  Check(Holders.Commit().IsSuccess(), "a class registers");

  Check(F.Run("inspect({1, 'two', true, nested = {x = 1}, f = print})"),
        "a table is passed");
  Check(Seen.Kind() == luna::ValueCategory::Table && Seen.Size() == 3 &&
            Seen.FieldCount() == 2,
        "a table reports its sequence and its fields");
  Check(Seen.Element(0).ToNumber() == 1.0 && Seen.Element(1).TextBytes() == "two" &&
            Seen.Element(2).ToBoolean() == true,
        "its elements read back");
  Check(Seen.Field("nested").Field("x").ToNumber() == 1.0,
        "a field of a field reads back");
  Check(Seen.Field("f").Kind() == luna::ValueCategory::Function,
        "a function is reported as one");
  Check(Seen.Field("missing").Kind() == luna::ValueCategory::Nil &&
            Seen.Element(99).Kind() == luna::ValueCategory::Nil,
        "a missing entry reads as nil");
  Check(Seen.Element(0).ToText() == "1" && !Seen.Field("nested").ToText(),
        "scalars have text and tables do not");
  bool NamedNested = false;
  for (std::size_t Index = 0; Index < Seen.FieldCount(); ++Index)
    NamedNested = NamedNested || Seen.FieldName(Index) == "nested";
  Check(NamedNested, "field names are listed");

  Check(F.Run("inspect(Holder.new())"), "an instance is passed");
  Check(Seen.Kind() == luna::ValueCategory::Userdata && Seen.IsUserdata() &&
            Seen.UserdataClassName() == "Holder" &&
            Seen.UserdataText() == "holder!" && Seen.UserdataIsLive() &&
            Seen.UserdataTarget() != nullptr,
        "an instance describes its class, its text and its object");
}

void TestHostAccess() {
  Fixture F;
  Check(F.Run("Config = { speed = 4, name = 'rex', nested = { depth = 2 } }\n"
              "Values = {1, 2, 3}\n"
              "Util = { twice = function(x) return x * 2 end }\n"
              "function Add(a, b) return a + b end\n"
              "function Greet(n) return 'hi ' .. n end\n"
              "function Boom() error('nope') end\n"
              "function Nothing() end"),
        "a script defines globals for the host");

  const luna::Outcome<double> Speed = F.State.Get<double>("Config.speed");
  Check(Speed.IsSuccess() && Speed.Value() == 4.0, "a number is read by path");
  const luna::Outcome<std::string> Name =
      F.State.Get<std::string>("Config.name");
  Check(Name.IsSuccess() && Name.Value() == "rex", "a string is read by path");
  Check(F.State.Get<double>("Config.nested.depth").ValueOr(0.0) == 2.0,
        "a nested path is read");
  const luna::Outcome<std::vector<double>> Items =
      F.State.Get<std::vector<double>>("Values");
  Check(Items.IsSuccess() && Items.Value().size() == 3 &&
            Items.Value()[2] == 3.0,
        "a table is read as a vector");
  const luna::Outcome<std::optional<double>> Absent =
      F.State.Get<std::optional<double>>("Config.absent");
  Check(Absent.IsSuccess() && !Absent.Value().has_value(),
        "an absent field reads as an empty optional");

  const luna::Outcome<double> Wrong = F.State.Get<double>("Config.name");
  Check(!Wrong.IsSuccess() && Wrong.Diagnostic() &&
            Wrong.Diagnostic()->Message().find("expected a number") !=
                std::string::npos,
        "a wrong type is refused with the reason");
  const luna::Outcome<double> Missing = F.State.Get<double>("Nowhere.value");
  Check(!Missing.IsSuccess() && Missing.Diagnostic() &&
            Missing.Diagnostic()->Message().find("'Nowhere' is nil") !=
                std::string::npos,
        "a missing parent names itself");
  Check(!F.State.Get<double>("Config..speed").IsSuccess() &&
            !F.State.Get<double>("").IsSuccess(),
        "a malformed path is refused");

  Check(F.State.Set("Config.speed", 9.5).IsSuccess() &&
            F.Run("assert(Config.speed == 9.5)"),
        "a field is assigned by path");
  Check(F.State.Set("Fresh", std::string("new")).IsSuccess() &&
            F.Run("assert(Fresh == 'new')"),
        "a new global is created");
  Check(F.State.Set("Config.tags", std::vector<std::string>{"a", "b"})
                .IsSuccess() &&
            F.Run("assert(#Config.tags == 2 and Config.tags[2] == 'b')"),
        "a container is assigned");
  const luna::Outcome<void> NoParent = F.State.Set("Nowhere.value", 1.0);
  Check(!NoParent.IsSuccess() && NoParent.Diagnostic(),
        "assigning under a missing table fails");

  Check(F.State.Call<double>("Add", 2, 3).ValueOr(0.0) == 5.0,
        "a global function is called with a result");
  Check(F.State.Call<std::string>("Greet", "bob").ValueOr("") == "hi bob",
        "a string literal is passed as text");
  Check(F.State.Call<double>("Util.twice", 21).ValueOr(0.0) == 42.0,
        "a function inside a table is called by path");
  Check(F.State.Call("Nothing").IsSuccess(), "a call without a result");

  const luna::Outcome<void> Raised = F.State.Call("Boom");
  Check(!Raised.IsSuccess() && Raised.Diagnostic() &&
            Raised.Diagnostic()->Message().find("nope") != std::string::npos,
        "a script error comes back as a diagnostic");
  const luna::Outcome<double> BadReturn = F.State.Call<double>("Greet", "x");
  Check(!BadReturn.IsSuccess() && BadReturn.Diagnostic() &&
            BadReturn.Diagnostic()->Message().find("return value") !=
                std::string::npos,
        "a result of the wrong type is refused");
  const luna::Outcome<void> NotCallable = F.State.Call("Config");
  Check(!NotCallable.IsSuccess() && NotCallable.Diagnostic() &&
            NotCallable.Diagnostic()->Message().find("is not a function") !=
                std::string::npos,
        "a call to a non-function is refused");

  const luna::Outcome<luna::Delegate<double(double, double)>> Held =
      F.State.Get<luna::Delegate<double(double, double)>>("Add");
  Check(Held.IsSuccess() && Held.Value().Invoke(4, 5).ValueOr(0.0) == 9.0,
        "a script function is kept as a delegate");

  F.State.RequestInterrupt("stop");
  const luna::Outcome<double> Stopped = F.State.Call<double>("Add", 1, 1);
  Check(!Stopped.IsSuccess() && Stopped.Diagnostic() &&
            Stopped.Diagnostic()->Category() ==
                luna::ErrorCategory::Interrupted,
        "a pending interrupt refuses a call");
  F.State.ClearInterrupt();
  Check(F.State.Call<double>("Add", 1, 1).IsSuccess(),
        "a call works again once the interrupt is cleared");
}

void TestDelegateReturns() {
  Fixture F;
  luna::Delegate<double(double)> Triple;
  luna::Delegate<std::string(std::string)> Shout;
  luna::Delegate<double()> Liar;
  luna::BindingRegistry Registry = F.State.Bindings();
  Registry.Register(
      "HoldTriple",
      [&Triple](luna::Delegate<double(double)> Given) { Triple = Given; });
  Registry.Register("HoldShout",
                    [&Shout](luna::Delegate<std::string(std::string)> Given) {
                      Shout = Given;
                    });
  Registry.Register("HoldLiar",
                    [&Liar](luna::Delegate<double()> Given) { Liar = Given; });
  Check(F.Run("HoldTriple(function(x) return x * 3 end)\n"
              "HoldShout(function(s) return s .. '!' end)\n"
              "HoldLiar(function() return 'text' end)"),
        "delegates with return types are captured");

  const auto Tripled = Triple.Invoke(7);
  Check(Tripled.IsSuccess() && Tripled.Value() == 21.0,
        "a delegate returns a number");
  const auto Shouted = Shout.Invoke("hey");
  Check(Shouted.IsSuccess() && Shouted.Value() == "hey!",
        "a delegate returns a string");
  const auto Lied = Liar.Invoke();
  Check(!Lied.IsSuccess() &&
            Lied.Diagnostic().find("return value") != std::string::npos,
        "a result of the wrong type fails the call");
}

// Invoke reuses one spare thread. It must come back clean after a failure,
// and a handler that invokes another delegate must not share it.
void TestDelegateThreadReuse() {
  Fixture F;
  luna::Delegate<double(double)> Outer;
  luna::Delegate<double(double)> Inner;
  luna::Delegate<void()> Thrower;
  luna::Delegate<void()> Waiter;
  luna::BindingRegistry Registry = F.State.Bindings();
  Registry.Register("Hold",
                    [&](luna::Delegate<double(double)> O,
                        luna::Delegate<double(double)> I,
                        luna::Delegate<void()> T, luna::Delegate<void()> W) {
                      Outer = O;
                      Inner = I;
                      Thrower = T;
                      Waiter = W;
                    });
  Registry.Register("CallInner", [&Inner](double Value) {
    return Inner.Invoke(Value).ValueOr(-1.0);
  });
  Registry.Register("wait", [](double Seconds) { luna::Suspend(Seconds); });
  Check(F.Run("Hold(function(x) return CallInner(x) + 1 end,\n"
              "     function(x) return x * 10 end,\n"
              "     function() error('boom') end,\n"
              "     function() wait(1) end)"),
        "the handlers are captured");

  Check(Outer.Invoke(2).ValueOr(0.0) == 21.0,
        "a handler that invokes another delegate gets both results");
  const auto Failed = Thrower.Invoke();
  Check(!Failed.IsSuccess() &&
            Failed.Diagnostic().find("boom") != std::string::npos,
        "a handler's error comes back: " + Failed.Diagnostic());
  Check(Inner.Invoke(3).ValueOr(0.0) == 30.0,
        "the thread is usable after a handler failed");
  Check(!Waiter.Invoke().IsSuccess(), "a handler cannot wait");
  Check(Inner.Invoke(4).ValueOr(0.0) == 40.0,
        "the thread is usable after a refused wait");
  for (int Round = 0; Round < 1000; ++Round)
    (void)Inner.Invoke(Round);
  Check(Outer.Invoke(1).ValueOr(0.0) == 11.0,
        "many invokes later, nesting still works");
}

} // namespace

// require loads each module once, waits inside a module, and names its errors.
void TestModules() {
  Fixture F;
  std::map<std::string, std::string> Sources = {
      {"util", "return { double = function(x) return x * 2 end }"},
      {"a", "return require('b')"},
      {"b", "return require('a')"},
      {"empty", "local x = 1"},
      {"broken", "local x = 1\nerror('bad module')\nreturn x"},
      {"syntax", "return +"},
      {"slow", "wait(1)\nreturn { value = 5 }"},
  };
  int Loads = 0;
  F.State.Bindings().Register("wait",
                              [](double Seconds) { luna::Suspend(Seconds); });
  Check(F.Run("assert(require == nil)"), "require is absent without a loader");
  Check(F.State
            .SetModuleLoader([&](std::string_view Name)
                                 -> std::optional<std::string> {
              ++Loads;
              if (Name == "throws")
                throw std::runtime_error("disk on fire");
              const auto Found = Sources.find(std::string(Name));
              if (Found == Sources.end())
                return std::nullopt;
              return Found->second;
            })
            .IsSuccess(),
        "a module loader installs");
  Check(F.Run("local u = require('util')\n"
              "assert(u.double(4) == 8)\n"
              "assert(require('util') == u)"),
        "a module is loaded and its value is shared");
  Check(Loads == 1, "a module is read once however often it is required");

  std::string Message;
  Check(!F.Run("require('a')", &Message) &&
            Message.find("requires itself") != std::string::npos,
        "a cycle is reported: " + Message);
  Check(!F.Run("require('missing')", &Message) &&
            Message.find("'missing' was not found") != std::string::npos,
        "a missing module is reported: " + Message);
  Check(!F.Run("require('empty')", &Message) &&
            Message.find("exactly one value") != std::string::npos,
        "a module that returns nothing is reported: " + Message);
  Check(!F.Run("require('broken')", &Message) &&
            Message.find("broken:2") != std::string::npos,
        "a module's error names the module and line: " + Message);
  Check(!F.Run("require('syntax')", &Message) &&
            Message.find("syntax:1") != std::string::npos,
        "a module that does not compile is reported: " + Message);
  Check(!F.Run("require('throws')", &Message) &&
            Message.find("disk on fire") != std::string::npos,
        "a loader exception becomes the script's error: " + Message);
  Check(!F.Run("require(5)", &Message) &&
            Message.find("module name") != std::string::npos,
        "a name that is not a string is refused: " + Message);
  Check(F.Run("assert(require('util').double(1) == 2)"),
        "require still works after failures");

  Check(F.Run("assert(require('slow').value == 5)"),
        "a module body may wait");
  const int Before = Loads;
  F.Run("Slow1, Slow2 = nil, nil");
  Sources["slow2"] = "wait(1)\nreturn {}";
  (void)F.State.Spawn("Slow1 = require('slow2')");
  (void)F.State.Spawn("Slow2 = require('slow2')");
  for (int Step = 0; Step < 4; ++Step)
    F.State.Tick(1.0);
  Check(F.Run("assert(Slow1 ~= nil and Slow1 == Slow2)"),
        "two tasks requiring a module that waits share one result");
  Check(Loads == Before + 1, "the second task waited instead of loading again");
}

void TestDirectoryLoader() {
  namespace fs = std::filesystem;
  const fs::path Root =
      fs::temp_directory_path() /
      ("luna-modules-" + std::to_string(std::chrono::steady_clock::now()
                                            .time_since_epoch()
                                            .count()));
  fs::create_directories(Root / "ui");
  fs::create_directories(Root / "lib");
  std::ofstream(Root / "ui" / "menu.luau") << "return 'menu'";
  std::ofstream(Root / "lib" / "init.luau") << "return 'lib'";
  std::ofstream(Root / "old.lua") << "return 'old'";
  std::ofstream(Root.parent_path() / "outside.luau") << "return 'outside'";

  luna::ModuleLoader Loader = luna::DirectoryLoader(Root);
  Check(Loader("ui/menu") == std::optional<std::string>("return 'menu'"),
        "a nested module is found");
  Check(Loader("./lib") == std::optional<std::string>("return 'lib'"),
        "a folder's init.luau is found");
  Check(Loader("old") == std::optional<std::string>("return 'old'"),
        "a .lua file is found");
  Check(!Loader("../outside"), "a path out of the root finds nothing");
  Check(!Loader((Root.parent_path() / "outside").generic_string()),
        "an absolute path finds nothing");
  Check(!Loader("ui\\menu"), "a backslash finds nothing");
  Check(!Loader("nothing"), "a missing module finds nothing");

  std::error_code LinkError;
  fs::create_symlink(Root.parent_path() / "outside.luau",
                     Root / "linked.luau", LinkError);
  if (!LinkError) {
    Check(!Loader("linked"), "a link outside the root finds nothing");
    luna::ModuleResolver Resolver = luna::DirectoryResolver(Root);
    Check(!Resolver.Resolve("linked", ""),
          "a resolver refuses a link outside the root too");
  }

  Fixture F;
  Check(F.State.SetModuleLoader(Loader).IsSuccess(),
        "a directory loader installs");
  Check(F.Run("assert(require('ui/menu') == 'menu')"),
        "a script requires a module from a directory");

  std::error_code Ignored;
  fs::remove_all(Root, Ignored);
  fs::remove(Root.parent_path() / "outside.luau", Ignored);
}

// Errors name the chunk they came from.
void TestNamedChunks() {
  luna::State State;
  const luna::ExecutionResult Failed =
      State.Execute("local x = 1\nerror('nope')", "boot.luau");
  Check(!Failed && Failed.Message().find("boot.luau:2") != std::string::npos,
        "an executed chunk's error carries its name: " + Failed.Message());

  const std::filesystem::path File =
      std::filesystem::temp_directory_path() / "luna-execute-file.luau";
  std::ofstream(File) << "Ran = true\nerror('from file')";
  const luna::ExecutionResult FromFile = State.ExecuteFile(File);
  Check(!FromFile && FromFile.Message().find(File.generic_string() + ":2") !=
                         std::string::npos,
        "a file's error carries its path: " + FromFile.Message());
  Check(State.Execute("assert(Ran == true)").IsSuccess(), "the file ran");
  std::filesystem::remove(File);

  const luna::ExecutionResult Missing =
      State.ExecuteFile(std::filesystem::temp_directory_path() /
                        "luna-no-such-file.luau");
  Check(!Missing && Missing.Message().find("cannot read") != std::string::npos,
        "a missing file is reported: " + Missing.Message());

  std::string Reported;
  luna::StateOptions Options;
  Options.OnTaskError = [&](const luna::TaskFailure &Failure) {
    Reported = Failure.Error.Where();
  };
  luna::State Spawner(Options);
  (void)Spawner.Spawn("error('spawned')", "worker.luau");
  Check(Reported.find("worker.luau:1") != std::string::npos,
        "a spawned task's error carries its name: " + Reported);
}

// StateOptions::Sandbox locks the globals but leaves registration working.
void TestSandboxOption() {
  luna::StateOptions Options;
  Options.Sandbox = true;
  luna::State State(Options);
  Check(State.Bindings().Register("Seven", [] { return 7; }).IsSuccess(),
        "a sandboxed state accepts a registration");
  Check(!State.Execute("_G.Injected = 1"), "scripts cannot write globals");
  Check(!State.Execute("Injected = 1"), "nor assign one by name");
  Check(!State.Execute("string.evil = 1"), "the libraries stay locked");

  luna::NamespaceBuilder Late = State.Bindings().RegisterNamespace("Late");
  Late.RegisterFunction("One", [] { return 1; });
  Check(Late.Commit().IsSuccess(), "a commit after scripts have run works");
  Check(State.Execute("assert(Seven() == 7 and Late.One() == 1)").IsSuccess(),
        "both registrations are visible");
  Check(!State.Execute("Late.Two = 2"), "a namespace is locked after commit");

  luna::ClassBuilder<Point> Points = State.Bindings().RegisterClass<Point>("P");
  Points.Factory("new", [] { return Point{}; }).Field("X", &Point::X);
  Check(Points.Commit().IsSuccess(), "a class registers in a sandboxed state");
  Check(State.Execute("local p = P.new() p.X = 3 assert(p.X == 3)")
            .IsSuccess(),
        "its instances are usable");

  luna::NamespaceBuilder Broken = State.Bindings().RegisterNamespace("Bad");
  Broken.RegisterValue("broken", []() -> Point * { return nullptr; });
  Check(!Broken.Commit().IsSuccess(), "a failing commit is refused");
  Check(!State.Execute("_G.Injected = 1") &&
            State.Execute("assert(Bad == nil)").IsSuccess(),
        "a failed commit leaves the globals locked and unchanged");

  Check(State
            .SetModuleLoader([](std::string_view) -> std::optional<std::string> {
              return std::string("return 11");
            })
            .IsSuccess(),
        "require installs in a sandboxed state");
  Check(State.Execute("assert(require('x') == 11)").IsSuccess(),
        "require works in a sandboxed state");
  Check(!State.Execute("require = nil"), "require itself is locked");
}

void TestResultHelpers() {
  luna::State State;
  const luna::RegistrationResult Ok = State.Bindings().Register("F", [] {});
  std::ostringstream Text;
  Text << Ok;
  Check(Ok && Ok.Message().empty() && Text.str() == "ok",
        "a success has no message and prints ok");

  const luna::ExecutionResult Failed = State.Execute("error('x')", "m");
  std::ostringstream Printed;
  Printed << Failed;
  Check(!Failed && Failed.Message() == Printed.str() &&
            Failed.Message().find("m:1") != std::string::npos,
        "a failure prints its located message: " + Failed.Message());

  const luna::Outcome<double> Missing = State.Get<double>("Nowhere");
  Check(!Missing && !Missing.Message().empty(),
        "an outcome carries its message too");
  std::ostringstream Diagnostic;
  Diagnostic << *Failed.Diagnostic();
  Check(Diagnostic.str() == Failed.Message(), "a diagnostic prints the same");
}

void TestBuilderConveniences() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();

  int Notified = 0;
  luna::ClassBuilder<Point> Points = Registry.RegisterClass<Point>("Point");
  Points.Factory("new", [] { return Point{}; })
      .Field("X", &Point::X,
             luna::PropertyPolicy::Notify(
                 [&](Point &Self, std::string_view Name) {
                   ++Notified;
                   Self.Sets = Name == "X" ? Self.Sets + 1 : Self.Sets;
                 }))
      .ReadOnlyField("Sets", &Point::Sets);
  Check(Points.Commit().IsSuccess(), "a class registers without a key");
  Check(F.Run("local p = Point.new()\n"
              "p.X = 4\n"
              "assert(p.X == 4 and p.Sets == 1)"),
        "a notifying field writes and then runs its hook");
  Check(Notified == 1, "the hook ran once");
  std::string Message;
  Check(!F.Run("Point.new().Sets = 3", &Message),
        "a read-only field refuses a write: " + Message);

  luna::NamespaceBuilder Space = Registry.RegisterNamespace("Own");
  Space.RegisterFunction("Later", [] { return 1; });
  luna::ClassBuilder<Bag> Bags = Space.RegisterClass<Bag>("Bag");
  Bags.Factory("new", [] { return Bag{}; });
  Check(Bags.Commit().IsSuccess(), "a namespaced class commits on its own");
  Check(F.Run("assert(Own.Bag.new() ~= nil and Own.Later == nil)"),
        "a class's commit does not publish the rest of its namespace");
  Check(Space.Commit().IsSuccess() && F.Run("assert(Own.Later() == 1)"),
        "the namespace's own commit publishes the rest");

  luna::ClassBuilder<Lazy> Loose = Registry.RegisterClass<Lazy>("Loose");
  const luna::RegistrationResult Nowhere = Loose.Stage();
  Check(!Nowhere && Nowhere.Message().find("Commit()") != std::string::npos,
        "staging a class with no namespace is refused: " + Nowhere.Message());

  luna::NamespaceBuilder Together = Registry.BeginBatch();
  Together.RegisterFunction("Make", [] { return Root{}; });
  luna::ClassBuilder<Root> Roots = Together.RegisterClass<Root>("Root");
  Roots.Method("Doubled", &Root::Doubled);
  enum class Mode : int { On = 1 };
  luna::EnumBuilder<Mode> Modes = Together.RegisterEnum<Mode>("Mode");
  Modes.Value("On", Mode::On);
  Check(Roots.Stage().IsSuccess() && Modes.Stage().IsSuccess(),
        "a class and an enum stage into a batch");
  Check(F.Run("assert(Root == nil and Mode == nil)"),
        "nothing staged is visible before the batch commits");
  Check(Together.Commit().IsSuccess() &&
            F.Run("assert(Make():Doubled() == 2 and Mode.On == 1)"),
        "the batch publishes its function, class and enum together");
}

// obj:Method() runs through __namecall. It has to behave exactly like looking
// the method up and calling it, for every kind of member.
void TestMethodCalls() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  double Waited = 0.0;
  luna::ClassBuilder<Root> Roots =
      Registry.RegisterClass<Root>("Root", luna::StableTypeKey("t.Root"));
  Roots.Factory("new", [] { return Root{}; })
      .Method("Doubled", &Root::Doubled)
      .Method("Pick",
              [](const Root &, double) { return std::string("number"); })
      .Method("Pick", [](const Root &, bool) { return std::string("boolean"); })
      .Method("Pause",
              [&Waited](Root &Self, double Seconds) {
                Waited += Seconds;
                Self.Value += 1.0;
                luna::Suspend(Seconds);
              })
      .Property("Value", [](const Root &Self) { return Self.Value; });
  Check(Roots.Commit().IsSuccess(), "a class with methods commits");

  luna::ClassBuilder<Child> Children =
      Registry.RegisterClass<Child>("Child", luna::StableTypeKey("t.Child"));
  Children.Factory("new", [] { return Child{}; });
  Children.BaseOf<Root>("Root");
  Check(Children.Commit().IsSuccess(), "a derived class commits");

  std::string Error;
  auto Run = [&](const char *What, const char *Source) {
    Error.clear();
    Check(F.Run(Source, &Error), std::string(What) + ": " + Error);
  };
  Run("a method call", "assert(Root.new():Doubled() == 2)");
  Run("a method read as a value and called",
      "local r = Root.new()\nlocal f = r.Doubled\nassert(f(r) == 2)");
  Run("an overloaded method picks by type",
      "local r = Root.new()\n"
      "assert(r:Pick(1) == 'number' and r:Pick(true) == 'boolean')");
  Run("an inherited method on a derived instance",
      "assert(Child.new():Doubled() == 2)");
  Run("IsA through a method call",
      "local c = Child.new()\nassert(c:IsA('Root') and not c:IsA('Bag'))");
  Run("the same name on two classes",
      "assert(Root.new():Doubled() == 2 and Child.new():Doubled() == 2)");

  Run("a method that waits suspends the chunk",
      "local r = Root.new()\nr:Pause(0.5)\nr:Pause(0.25)\n"
      "assert(r.Value == 3)");
  Check(Waited == 0.75, "both waits ran");

  Check(!F.Run("Root.new():Missing()", &Error), "a missing method fails");
  Check(Error.find("Missing") != std::string::npos,
        "the failure names the missing method: " + Error);
  Check(!F.Run("Root.new():Value()", &Error),
        "a property called as a method fails like calling its value");
  Check(!F.Run("\nRoot.new():Pick('text')", &Error) &&
            Error.find(":2:") != std::string::npos,
        "a failed method call reports the script line: " + Error);

  // A later commit adds a method; calls made before must not hide it.
  Run("a method call before the class is extended",
      "assert(Root.new():Doubled() == 2)");
  luna::ClassBuilder<Root> More = Registry.RegisterClass<Root>("Root");
  More.Method("Tripled", [](const Root &Self) { return Self.Value * 3.0; });
  Check(More.Commit().IsSuccess(), "the class is extended");
  Run("a method added by a later commit",
      "local r = Root.new()\nassert(r:Tripled() == 3 and r:Doubled() == 2)");
}

enum class Shade { Light = 1, Dark = 2 };
enum class Tone { Calm = 1, Loud = 2 };

// Definitions are declaration syntax, so Luau's own parser checks them.
bool ParsesAsDefinitions(const std::string &Text, std::string &Problem) {
  Luau::Allocator Allocator;
  Luau::AstNameTable Names(Allocator);
  Luau::ParseOptions Options;
  Options.allowDeclarationSyntax = true;
  const Luau::ParseResult Parsed =
      Luau::Parser::parse(Text.data(), Text.size(), Names, Allocator, Options);
  if (Parsed.errors.empty())
    return true;
  Problem = Parsed.errors.front().getMessage() + " on line " +
            std::to_string(Parsed.errors.front().getLocation().begin.line + 1);
  return false;
}

void TestTypedDefinitions() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Point> Points =
      Registry.RegisterClass<Point>("Geo.Point", luna::StableTypeKey("td.Point"));
  Points.Factory("new", [](double X, double Y) { return Point{X, Y}; });
  Points.Property("Length",
                  [](const Point &P) { return std::sqrt(P.X * P.X + P.Y * P.Y); });
  Points.Property(
      "X", [](const Point &P) { return P.X; },
      [](Point &P, double Value) { P.X = Value; });
  Points.Method("Scaled", &Point::Scaled);
  Points.Method("Text", &Point::Text);
  Points.Method("Move", [](Point &P, double Dx) { P.X += Dx; });
  Points.Method("Move", [](Point &P, double Dx, double Dy) {
    P.X += Dx;
    P.Y += Dy;
  });
  Points.Constant("Origin", luna::OwnedValue(0.0));
  Check(Points.Commit().IsSuccess(), "a typed class registers");

  Registry.Register("Sum", [](std::vector<double> Values) {
    double Total = 0.0;
    for (const double Value : Values)
      Total += Value;
    return Total;
  });
  Registry.Register("Count", [](std::map<std::string, double> Table) {
    return static_cast<double>(Table.size());
  });
  Registry.Register("Split", [](std::string Text) {
    return std::make_tuple(Text, static_cast<double>(Text.size()), true);
  });
  Registry.Register("Find",
                    [](std::string) -> std::optional<Point> { return std::nullopt; });
  Registry.Register("Each", [](luna::Delegate<bool(double, std::string)>) {});
  Registry.Register("Print", [](std::string, luna::ArgumentPack) {});
  Registry.Register("Later", [] { return luna::Promise<double>(); });
  Registry.RegisterEnum<Shade>("Shade")
      .Value("Light", Shade::Light)
      .Value("Dark", Shade::Dark)
      .Commit();
  Registry.RegisterEnum<Tone>("Tone")
      .AsObjects()
      .Value("Calm", Tone::Calm)
      .Value("Loud", Tone::Loud)
      .Commit();
  Registry.RegisterNamespace("Geo")
      .RegisterConstant("Scale", luna::OwnedValue(2.0))
      .Commit();
  static luna::Signal<void(double, std::string)> Changed;
  luna::RegisterSignal(Registry, "Changed", luna::StableTypeKey("td.Changed"),
                       Changed);

  const std::string Body = F.State.Definitions();
  auto Has = [&Body](const char *Text) {
    return Body.find(Text) != std::string::npos;
  };
  Check(Has("declare extern type Point with\n"),
        "a namespaced class is declared by its last name");
  Check(Has("    read Length: number\n"), "a property without a setter is read");
  Check(Has("    X: number\n"), "a property with a setter is writable");
  Check(Has("    function Scaled(self, arg1: number): Point\n"),
        "a method names its parameter and return types, a class by name");
  Check(Has("    function Text(self): string\n"), "a const method is declared");
  Check(Has("    Move: ((self: Point, number) -> ()) & ((self: Point, number, "
            "number) -> ())\n"),
        "an overloaded method is an intersection that takes self");
  Check(Has("    function IsA(self, arg1: string): boolean\n"),
        "IsA, which luna installs, is declared");
  Check(Has("        new: (number, number) -> Point,\n") &&
            Has("        Origin: number,\n") && Has("    Scale: number,\n"),
        "statics and constants sit in the namespace's table");
  Check(Has("declare Sum: ({number}) -> number"), "a vector is an array type");
  Check(Has("declare Count: ({[string]: number}) -> number\n"),
        "a map is an indexer type");
  Check(Has("declare Split: (string) -> (string, number, boolean)\n"),
        "a tuple returns several values");
  Check(Has("declare Find: (string) -> Point?\n"),
        "an optional return may be nil");
  Check(Has("declare Each: ((number, string) -> boolean) -> ()\n"),
        "a delegate parameter is a function type");
  Check(Has("declare Print: (string, ...any) -> ()\n"),
        "an ArgumentPack makes the rest variadic");
  Check(Has("declare Later: () -> number\n"),
        "a promise returns what it resolves with");
  Check(Has("declare Shade: {\n    Dark: number,\n    Light: number,\n}"),
        "a plain enum's values are numbers");
  Check(Has("declare extern type EnumItem with\n") &&
            Has("    Calm: EnumItem,\n"),
        "an enum of objects declares EnumItem");
  Check(Has("    function Connect(self, arg1: (number, string) -> ()): number\n") &&
            Has("declare Changed: Changed"),
        "a signal's Connect takes a typed handler, and the global is the "
        "instance");

  std::string Problem;
  Check(ParsesAsDefinitions(Body, Problem),
        "Luau parses the definitions" +
            (Problem.empty() ? std::string() : ": " + Problem));

  const luna::ReflectionSnapshot Snapshot = F.State.Reflection();
  const luna::SymbolType *Sum = nullptr;
  const luna::SymbolType *Move = nullptr;
  for (const luna::Symbol &Entry : Snapshot.Symbols()) {
    if (Entry.QualifiedName() == "Sum")
      Sum = Entry.Type();
    if (Entry.QualifiedName() == "Geo.Point.Move")
      Move = Entry.Type();
  }
  Check(Sum && Sum->Parameters.size() == 1 && Sum->Parameters[0] == "{number}" &&
            Sum->Returns == "number" && !Sum->Method,
        "a symbol reports its parameter and return types");
  Check(Move && Move->Method && Move->Overloads.size() == 2 &&
            Move->Overloads[1].Parameters.size() == 2,
        "an overloaded method reports each candidate without its receiver");
}

const luna::CallStatistic *FindCall(const std::vector<luna::CallStatistic> &List,
                                    const std::string &Name) {
  for (const luna::CallStatistic &Entry : List) {
    if (Entry.Name == Name)
      return &Entry;
  }
  return nullptr;
}

void TestCallStatistics() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  Registry.Register("Add", [](double A, double B) { return A + B; });
  luna::ClassBuilder<Point> Points =
      Registry.RegisterClass<Point>("Point", luna::StableTypeKey("cs.Point"));
  Points.Factory("new", [] { return Point{1.0, 2.0}; });
  Points.Method("Sum", &Point::Sum);
  Points.Field("X", &Point::X);
  Points.Commit();

  Check(F.Run("for i = 1, 10 do Add(i, i) end"), "calls run before counting");
  Check(F.State.CallStatistics().empty(), "nothing is counted until asked");
  Check(!F.State.Statistics().CallStatistics, "call statistics start off");

  F.State.EnableCallStatistics();
  Check(F.State.Statistics().CallStatistics, "call statistics are on");
  Check(F.Run("for i = 1, 5 do Add(i, i) end\n"
              "local p = Point.new()\n"
              "for i = 1, 3 do local s = p:Sum() local x = p.X end\n"
              "p.X = 4"),
        "counted calls still work");
  std::vector<luna::CallStatistic> Stats = F.State.CallStatistics();
  const luna::CallStatistic *Add = FindCall(Stats, "Add");
  const luna::CallStatistic *Sum = FindCall(Stats, "Point.Sum");
  const luna::CallStatistic *Field = FindCall(Stats, "Point.X");
  const luna::CallStatistic *New = FindCall(Stats, "Point.new");
  Check(Add && Add->Calls == 5 && Add->Time.count() > 0,
        "a function's calls are counted and timed");
  Check(Sum && Sum->Calls == 3, "a method call through __namecall is counted");
  Check(Field && Field->Calls == 4, "a field's reads and writes are counted");
  Check(New && New->Calls == 1, "a factory is counted");

  Check(F.Run("assert(not pcall(Add, 'x', 1))"), "a bad call fails as before");
  Stats = F.State.CallStatistics();
  Add = FindCall(Stats, "Add");
  Check(Add && Add->Calls == 6 && Add->Errors == 1,
        "a call that raises is counted as an error");

  Registry.Register("Late", [] { return 1.0; });
  Registry.Register("Add", [](std::string A, std::string B) { return A + B; });
  Check(F.Run("Late() Late() assert(Add('a', 'b') == 'ab')"),
        "callables registered while counting work");
  Stats = F.State.CallStatistics();
  Check(FindCall(Stats, "Late") && FindCall(Stats, "Late")->Calls == 2,
        "a callable registered while counting is counted");
  Check(FindCall(Stats, "Add") && FindCall(Stats, "Add")->Calls == 7,
        "an overload's calls count under its name");

  F.State.DisableCallStatistics();
  Check(F.Run("Add(1, 2) Late() local p = Point.new() p:Sum()"),
        "calls work once counting stops");
  Stats = F.State.CallStatistics();
  Check(FindCall(Stats, "Late") && FindCall(Stats, "Late")->Calls == 2,
        "nothing is counted once disabled");

  F.State.ResetCallStatistics();
  Check(F.State.CallStatistics().empty(), "a reset clears the counts");
  F.State.EnableCallStatistics({false});
  Check(F.Run("Add(1, 2)"), "an untimed count runs the call");
  Stats = F.State.CallStatistics();
  Add = FindCall(Stats, "Add");
  Check(Add && Add->Calls == 1 && Add->Time.count() == 0,
        "untimed counting counts without timing");
  F.State.DisableCallStatistics();
}

void TestRuntimeStatistics() {
  luna::StateOptions Options;
  Options.MemoryLimitBytes = 64u << 20;
  luna::State State(Options);
  luna::BindingRegistry Registry = State.Bindings();
  (void)luna::RegisterTaskLibrary(Registry);
  static int Key = 0;
  Registry.Register("park", [] { luna::WaitForSignal(&Key); });

  const luna::RuntimeStatistics Before = State.Statistics();
  Check(Before.MemoryUsed > 0 && Before.MemoryLimit == (64u << 20) &&
            Before.GcHeapBytes > 0 && Before.GcRunning,
        "memory and the collector are reported");
  Check(Before.Tasks == 0 && Before.Symbols > 0 && Before.Callables > 0,
        "an idle state has symbols and callables and no tasks");

  (void)State.Spawn("wait(5)");
  (void)State.Spawn("wait(5)");
  (void)State.Spawn("park()");
  (void)State.Spawn("error('boom')");
  const luna::RuntimeStatistics During = State.Statistics();
  Check(During.Tasks == 3 && During.TasksSleeping == 2 &&
            During.TasksParked == 1 && During.TasksReady == 0,
        "tasks are counted by what they wait for");
  Check(During.TasksStarted >= 4 && During.TasksFailed == 1,
        "started and failed tasks are counted");

  (void)State.Execute("junk = {} for i = 1, 20000 do junk[i] = {} end junk = nil");
  Check(State.CollectGarbage() > 0, "a full collection frees what is garbage");
}

void TestProfiler() {
  Fixture F;
  luna::ProfilerOptions Options;
  Options.Interval = std::chrono::microseconds(200);
  Check(F.State.StartProfiler(Options), "the profiler starts");
  Check(!F.State.StartProfiler(Options), "a second start is refused");
  Check(F.State.IsProfiling() && F.State.Statistics().Profiling,
        "the state reports profiling");
  Check(F.Run("local function busy(n)\n"
              "  local t = 0\n"
              "  for i = 1, n do t = t + math.sqrt(i) end\n"
              "  return t\n"
              "end\n"
              "local function outer()\n"
              "  local start = os.clock()\n"
              "  while os.clock() - start < 0.15 do busy(2000) end\n"
              "end\n"
              "outer()"),
        "a profiled script runs");
  const luna::ProfileReport Report = F.State.StopProfiler();
  Check(!F.State.IsProfiling(), "the profiler stops");
  Check(Report.Samples() > 5 && Report.Duration().count() > 0,
        "samples are taken");
  const luna::ProfileEntry *Busy = nullptr;
  for (const luna::ProfileEntry &Entry : Report.Functions()) {
    if (Entry.Function == "busy")
      Busy = &Entry;
  }
  Check(Busy && Busy->Chunk == "luna" && Busy->Line == 1 && Busy->Self > 0 &&
            Busy->Total >= Busy->Self,
        "a hot function is found with its chunk and line");
  Check(Report.Folded().find("outer (luna:6);busy (luna:1) ") !=
            std::string::npos,
        "the folded stacks run outermost first");

  F.State.RequestInterrupt("stopped");
  Check(!F.Run("while true do end"), "an interrupt still works after profiling");
  F.State.ClearInterrupt();
  Check(F.Run("local x = 0 for i = 1, 1000 do x = x + i end"),
        "a script runs after the profiler stopped");
}

void TestPromises() {
  std::function<void()> Work;
  luna::Promise<int> Submitted = luna::Async(
      [] { return 42; }, [&Work](std::function<void()> Job) {
        Work = std::move(Job);
      });
  Check(Work && !Submitted.IsSettled(), "Async submits work to the host");
  Work();
  Check(Submitted.IsSettled(), "the submitted work settles its promise");
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  (void)luna::RegisterTaskLibrary(Registry);
  std::vector<luna::Promise<double>> Pending;
  Registry.Register("later", [&Pending] {
    luna::Promise<double> Result;
    Pending.push_back(Result);
    return Result;
  });
  Registry.Register("ready", [] {
    luna::Promise<std::string> Result;
    Result.Resolve("now");
    return Result;
  });
  Registry.Register("refused", [] {
    luna::Promise<double> Result;
    Result.Reject("no");
    return Result;
  });
  Registry.Register("pair", [] {
    luna::Promise<std::tuple<double, std::string>> Result;
    Result.Resolve({1.0, "a"});
    return Result;
  });
  Registry.Register("done", [] {
    luna::Promise<> Result;
    Result.Resolve();
    return Result;
  });
  Registry.Register("abandoned", [] { return luna::Promise<double>(); });
  Registry.Register("compute",
                    [](double X) { return luna::Async([X] { return X * 2.0; }); });
  Registry.Register("thrower", [] {
    return luna::Async([]() -> double { throw std::runtime_error("bad input"); });
  });
  Registry.Register("future", [] {
    return luna::FromFuture(std::async(std::launch::async, [] { return 7.0; }));
  });

  Check(F.Run("assert(ready() == 'now')"), "a settled promise gives its value");
  Check(F.Run("local a, b = pair() assert(a == 1 and b == 'a')"),
        "a promise of a tuple gives several values");
  Check(F.Run("done()"), "a promise of nothing resolves");
  std::string Error;
  Check(!F.Run("refused()", &Error) && Error.find("no") != std::string::npos,
        "a rejected promise raises its message");

  luna::TaskHandle Waiting = F.State.SpawnTask("local v = later() return v + 1");
  Check(!Waiting.IsDone() && Pending.size() == 1,
        "a pending promise parks the task");
  std::thread Worker([Settle = Pending.back()] { Settle.Resolve(41.0); });
  Worker.join();
  Check(!Waiting.IsDone(), "resolving from a thread waits for the state's thread");
  F.State.Tick(0.0);
  Check(Waiting.Status() == luna::TaskStatus::Succeeded &&
            Waiting.Results().At(0).AsNumber() == 42.0,
        "the task resumes with the value at the next tick");

  luna::TaskHandle Rejected = F.State.SpawnTask("return later()");
  std::thread Refuser([Settle = Pending.back()] { Settle.Reject("gone"); });
  Refuser.join();
  F.State.Tick(0.0);
  Check(Rejected.Status() == luna::TaskStatus::Failed && Rejected.Error() &&
            Rejected.Error()->Message().find("luna:1: gone") != std::string::npos,
        "a rejection raises at the call that waited");

  luna::TaskHandle Caught =
      F.State.SpawnTask("local ok, e = pcall(later) return ok, e");
  Pending.back().Reject("caught");
  F.State.Tick(0.0);
  Check(Caught.IsDone() && !Caught.Results().At(0).AsBoolean(true) &&
            Caught.Results().At(1).AsString().find("caught") !=
                std::string::npos,
        "a script can catch a rejection with pcall");

  luna::TaskHandle Abandoned = F.State.SpawnTask("return abandoned()");
  F.State.Tick(0.0);
  Check(Abandoned.Status() == luna::TaskStatus::Failed &&
            Abandoned.Error()->Message().find("abandoned") != std::string::npos,
        "a promise nobody keeps rejects");

  luna::TaskHandle Computed = F.State.SpawnTask("return compute(21)");
  Check(F.State.Await(Computed, std::chrono::milliseconds(5000)).IsSuccess() &&
            Computed.Results().At(0).AsNumber() == 42.0,
        "Async runs work on a thread and Await waits for it");
  luna::TaskHandle Threw = F.State.SpawnTask("return thrower()");
  (void)F.State.Await(Threw, std::chrono::milliseconds(5000));
  Check(Threw.Status() == luna::TaskStatus::Failed &&
            Threw.Error()->Message().find("bad input") != std::string::npos,
        "an exception in Async work rejects the promise");
  luna::TaskHandle Future = F.State.SpawnTask("return future()");
  Check(F.State.Await(Future, std::chrono::milliseconds(5000)).IsSuccess() &&
            Future.Results().At(0).AsNumber() == 7.0,
        "FromFuture waits for a std::future");

  luna::Delegate<double()> Held;
  Registry.Register("hold", [&Held](luna::Delegate<double()> Fn) { Held = Fn; });
  Check(F.Run("hold(function() return later() end)"), "a handler is held");
  const auto Invoked = Held.Invoke();
  Check(!Invoked.IsSuccess() &&
            Invoked.Diagnostic().find("cannot wait here") != std::string::npos,
        "a promise cannot be awaited where nothing can yield");

  const luna::ExecutionResult Parked = F.State.Execute("later()");
  Check(Parked.IsSuccess() && Parked.IsPending(),
        "Execute of a script awaiting a promise is pending");
}

void TestTaskHandles() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  (void)luna::RegisterTaskLibrary(Registry);

  luna::TaskHandle Quick = F.State.SpawnTask("return 1, 'two', {3}");
  Check(Quick.IsValid() && Quick.Status() == luna::TaskStatus::Succeeded &&
            Quick.Results().Size() == 3 &&
            Quick.Results().At(1).AsString() == "two" &&
            Quick.Results().At(2).IsTable(),
        "a task's return values are kept");

  luna::TaskHandle Late = F.State.SpawnTask("wait(1) error('late')");
  Check(!Late.IsDone() && Late.Id() != 0, "a waiting task is running");
  F.State.Tick(1.0);
  Check(Late.Status() == luna::TaskStatus::Failed && Late.Error() &&
            Late.Error()->Message().find("late") != std::string::npos,
        "a task's failure is kept");

  luna::TaskHandle Broken = F.State.SpawnTask("this is not luau");
  Check(Broken.Status() == luna::TaskStatus::Failed && Broken.Error() &&
            Broken.Error()->Category() == luna::ErrorCategory::Compile,
        "source that does not compile gives a failed handle");

  luna::Delegate<double(double)> Held;
  Registry.Register("hold",
                    [&Held](luna::Delegate<double(double)> Fn) { Held = Fn; });
  Check(F.Run("hold(function(x) wait(2) return x * 3 end)"), "a function is held");
  const std::uint64_t Deferred = Held.Defer(5.0);
  luna::TaskHandle Tracked = F.State.Track(Deferred);
  Check(Tracked.IsValid() && !Tracked.IsDone() && Tracked.Id() == Deferred,
        "a running task can be tracked by its handle");
  bool Told = false;
  Tracked.OnDone([&Told](const luna::TaskHandle &Done) {
    Told = Done.Status() == luna::TaskStatus::Succeeded;
  });
  const double ClockBefore = F.State.Statistics().Clock;
  Check(F.State.Await(Tracked).IsSuccess() &&
            Tracked.Results().At(0).AsNumber() == 15.0 && Told,
        "Await runs a task to its end and OnDone hears of it");
  Check(F.State.Statistics().Clock >= ClockBefore + 2.0,
        "Await moves the clock on as Execute does");
  bool ToldAtOnce = false;
  Tracked.OnDone([&ToldAtOnce](const luna::TaskHandle &) { ToldAtOnce = true; });
  Check(ToldAtOnce, "OnDone on a finished task is called at once");

  luna::TaskHandle Long = F.State.SpawnTask("wait(100)");
  Check(Long.Cancel() && Long.Status() == luna::TaskStatus::Cancelled &&
            Long.Error(),
        "a cancelled task's handle says so");
  Check(!F.State.Track(987654321).IsValid(), "an unknown handle is not tracked");

  luna::TaskBudget Budget;
  Budget.Instructions = 100;
  luna::TaskHandle Cancelled = F.State.SpawnTask("wait(100)", "cancelled", Budget);
  Cancelled.OnDone([&F](const luna::TaskHandle &) {
    for (int Index = 0; Index < 128; ++Index)
      (void)F.State.Spawn("wait(100)");
  });
  Check(Cancelled.Cancel() && Cancelled.IsDone() &&
            F.State.PendingTasks() == 128,
        "cancelling a budgeted task lets its callback grow the task list");
  Check(F.State.Reset() && F.State.PendingTasks() == 0,
        "the tasks started by the callback can all be reset");

  luna::TaskHandle Reset = F.State.SpawnTask("wait(100)");
  bool SpawnRefused = false;
  Reset.OnDone([&F, &SpawnRefused](const luna::TaskHandle &) {
    SpawnRefused = F.State.Spawn("wait(100)") == 0;
  });
  Check(F.State.Reset() && SpawnRefused && F.State.PendingTasks() == 0,
        "a reset callback cannot start another task");

  luna::Chunk Summed =
      F.State.Load("local a, b = ... wait(1) return a + b", "sum");
  luna::ValuePack Arguments;
  Arguments.Append(luna::OwnedValue(2.0));
  Arguments.Append(luna::OwnedValue(3.0));
  luna::TaskHandle Started = Summed.Start(Arguments);
  Check(Started.IsValid() && !Started.IsDone(), "a chunk starts as a task");
  F.State.Tick(1.0);
  Check(Started.Results().At(0).AsNumber() == 5.0,
        "a chunk's task keeps what it returned");

  static int Key = 0;
  Registry.Register("park", [] { luna::WaitForSignal(&Key); });
  luna::TaskHandle Parked = F.State.SpawnTask("park() return 'woken'");
  Check(F.State.Await(Parked).IsPending(),
        "awaiting a parked task with no time to wait is pending");
  std::thread Poster([&F] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    F.State.PostWake(&Key);
  });
  const luna::ExecutionResult Woken =
      F.State.Await(Parked, std::chrono::milliseconds(5000));
  Poster.join();
  Check(Woken.IsSuccess() && !Woken.IsPending() &&
            Parked.Results().At(0).AsString() == "woken",
        "Await waits for another thread's wake");
}

void TestModuleReload() {
  Fixture F;
  (void)luna::RegisterTaskLibrary(F.State.Bindings());
  Check(!F.State.ReloadModule("counter").IsSuccess(),
        "nothing reloads before require is installed");
  std::map<std::string, std::string> Sources;
  Sources["counter"] =
      "local M = {} M.version = 1 function M.get() return 'v1' end return M";
  Sources["number"] = "return 10";
  Sources["slow"] = "task.wait(1) return { n = 1 }";
  (void)F.State.SetModuleLoader(
      [&Sources](std::string_view Name) -> std::optional<std::string> {
        const auto Found = Sources.find(std::string(Name));
        if (Found == Sources.end())
          return std::nullopt;
        return Found->second;
      });
  Check(F.Run("held = require('counter') getter = held.get\n"
              "value = require('number') slow = require('slow')\n"
              "assert(held.get() == 'v1')"),
        "modules load");
  Check(F.State.LoadedModules() ==
            std::vector<std::string>{"counter", "number", "slow"},
        "the loaded modules are listed");

  Sources["counter"] = "local M = {} M.version = 2\n"
                       "function M.get() return 'v2' end M.extra = true return M";
  Check(F.State.ReloadModule("counter").IsSuccess(), "a module reloads");
  Check(F.Run("assert(held.version == 2 and held.get() == 'v2' and held.extra)\n"
              "assert(require('counter') == held)\n"
              "assert(getter() == 'v1')"),
        "a reloaded table is patched in place; a function taken out of it "
        "stays the old one");
  Sources["counter"] = "return { version = 3 }";
  Check(F.State.ReloadModule("counter").IsSuccess() &&
            F.Run("assert(held.get == nil and held.version == 3)"),
        "a field the new body drops is removed");

  Sources["number"] = "return 20";
  Check(F.State.ReloadModule("number").IsSuccess() &&
            F.Run("assert(value == 10 and require('number') == 20)"),
        "a value that is not a table is replaced");
  Sources["counter"] = "return { version = 4 }";
  Check(F.State.ReloadModule("counter", luna::ReloadMode::Replace).IsSuccess() &&
            F.Run("assert(held.version == 3)\n"
                  "assert(require('counter').version == 4)"),
        "Replace leaves the old table alone");

  Sources["number"] = "return (";
  const luna::ExecutionResult Bad = F.State.ReloadModule("number");
  Check(!Bad.IsSuccess() && F.Run("assert(require('number') == 20)"),
        "a reload that does not compile keeps the old value");
  Sources["number"] = "error('broken')";
  Check(!F.State.ReloadModule("number").IsSuccess() &&
            F.Run("assert(require('number') == 20)"),
        "a reload that fails keeps the old value");
  Check(!F.State.ReloadModule("missing").IsSuccess(),
        "a module that is not loaded cannot be reloaded");

  Sources["slow"] = "task.wait(1) return { n = 2 }";
  Check(F.State.ReloadModule("slow").IsSuccess() && F.Run("assert(slow.n == 2)"),
        "a module body that waits reloads");

  Check(F.State.UnloadModule("number") && !F.State.UnloadModule("number"),
        "a module unloads once");
  Sources["number"] = "return 30";
  Check(F.Run("assert(require('number') == 30)"),
        "an unloaded module runs again on the next require");

  const std::filesystem::path Folder =
      std::filesystem::temp_directory_path() / "luna-module-watch-test";
  std::error_code Ignored;
  std::filesystem::remove_all(Folder, Ignored);
  std::filesystem::create_directories(Folder);
  {
    std::ofstream(Folder / "shapes.luau") << "return { sides = 3 }";
  }
  luna::State Watched;
  luna::ModuleWatcher Watcher(Folder);
  (void)Watched.SetModuleLoader(Watcher.Loader());
  Check(Watched.Execute("shapes = require('shapes')").IsSuccess() &&
            Watcher.Changed().empty(),
        "a watched module loads and has not changed");
  {
    std::ofstream(Folder / "shapes.luau") << "return { sides = 4 }";
  }
  std::filesystem::last_write_time(
      Folder / "shapes.luau",
      std::filesystem::last_write_time(Folder / "shapes.luau") +
          std::chrono::seconds(5));
  const std::vector<std::string> Changed = Watcher.Changed();
  Check(Changed == std::vector<std::string>{"shapes"},
        "a written module file is reported");
  for (const std::string &Name : Changed)
    (void)Watched.ReloadModule(Name);
  Check(Watcher.Changed().empty() &&
            Watched.Execute("assert(shapes.sides == 4)").IsSuccess(),
        "reloading a changed module picks the new file up");
  std::filesystem::remove_all(Folder, Ignored);
}

void TestDebugger() {
  Fixture F;
  (void)luna::RegisterTaskLibrary(F.State.Bindings());
  luna::Debugger Debug = F.State.Debug();
  Check(Debug.IsValid() && F.State.Statistics().Debugging,
        "a debugger attaches");

  const char *Calc = "local scale = 10\n"
                     "local function add(a, b)\n"
                     "  local sum = a + b\n"
                     "  return sum * scale\n"
                     "end\n"
                     "local total = 0\n"
                     "for i = 1, 3 do\n"
                     "  total = total + add(i, 1)\n"
                     "end\n"
                     "result = total\n";

  struct Seen {
    luna::PauseReason Reason = luna::PauseReason::Pause;
    std::string Chunk;
    int Line = 0;
    std::vector<luna::StackFrame> Frames;
    std::vector<luna::DebugVariable> Locals;
    std::vector<luna::DebugVariable> Upvalues;
    std::string Evaluated;
  };
  std::vector<Seen> Pauses;
  std::vector<luna::ResumeAction> Plan;
  Debug.SetPauseHandler([&](luna::PausedScript &Script) {
    Seen One;
    One.Reason = Script.Reason();
    One.Chunk = Script.Chunk();
    One.Line = Script.Line();
    One.Frames = Script.Frames();
    One.Locals = Script.Locals();
    One.Upvalues = Script.Upvalues();
    One.Evaluated = Script.Evaluate("a * 100 + b").ValueOr("error");
    Pauses.push_back(std::move(One));
    if (Plan.empty())
      return luna::ResumeAction::Continue;
    const luna::ResumeAction Next = Plan.front();
    Plan.erase(Plan.begin());
    return Next;
  });

  const std::uint32_t InAdd = Debug.SetBreakpoint("calc", 3);
  Check(InAdd != 0, "a breakpoint is set before its chunk loads");
  Check(F.State.Execute(Calc, "calc").IsSuccess() &&
            F.State.Get<double>("result").ValueOr(0.0) == 90.0,
        "a script with a breakpoint runs to the end");
  Check(Pauses.size() == 3, "the breakpoint pauses once per call");
  if (!Pauses.empty()) {
    const Seen &First = Pauses.front();
    auto Named = [](const std::vector<luna::DebugVariable> &List,
                    const char *Name) -> const luna::DebugVariable * {
      for (const luna::DebugVariable &Variable : List) {
        if (Variable.Name == Name)
          return &Variable;
      }
      return nullptr;
    };
    Check(First.Reason == luna::PauseReason::Breakpoint &&
              First.Chunk == "calc" && First.Line == 3,
          "a pause reports its reason, chunk and line");
    Check(First.Frames.size() >= 2 && First.Frames[0].Function == "add" &&
              First.Frames[0].Line == 3 && First.Frames[0].LineDefined == 2 &&
              First.Frames[1].Line == 8 && First.Frames[1].Chunk == "calc",
          "the stack lists the paused function and its caller");
    const luna::DebugVariable *A = Named(First.Locals, "a");
    Check(A && A->Value == "1" && A->Type == "number" &&
              Named(First.Locals, "b"),
          "the paused frame's locals are read");
    const luna::DebugVariable *Scale = Named(First.Upvalues, "scale");
    Check(Scale && Scale->Value == "10", "the paused function's upvalues are read");
    Check(First.Evaluated == "101" && Pauses[1].Evaluated == "201",
          "an expression is evaluated in the paused frame");
  }
  const std::vector<luna::Breakpoint> Points = Debug.Breakpoints();
  Check(Points.size() == 1 && Points[0].ResolvedLine == 3 && Points[0].Hits == 3,
        "a breakpoint reports where it took effect and how often it was hit");

  Debug.RemoveBreakpoint(InAdd);
  Pauses.clear();
  Debug.SetBreakpoint("calc", 3, "a == 2");
  Check(F.State.Execute(Calc, "calc").IsSuccess() && Pauses.size() == 1 &&
            Pauses[0].Evaluated == "201",
        "a conditional breakpoint pauses only when its condition holds");
  Debug.ClearBreakpoints();

  Pauses.clear();
  Check(F.State.Execute(Calc, "calc").IsSuccess() && Pauses.empty(),
        "with no breakpoints nothing pauses");

  // Break on the call, step into add, over its first line, out to the caller.
  Debug.SetBreakpoint("calc", 8);
  Plan = {luna::ResumeAction::StepIn, luna::ResumeAction::StepOver,
          luna::ResumeAction::StepOut, luna::ResumeAction::Continue};
  Check(F.State.Execute(Calc, "calc").IsSuccess() &&
            F.State.Get<double>("result").ValueOr(0.0) == 90.0,
        "a stepped script still computes its result");
  Check(Pauses.size() >= 6, "stepping pauses where asked");
  if (Pauses.size() >= 6) {
    Check(Pauses[0].Reason == luna::PauseReason::Breakpoint &&
              Pauses[0].Line == 8,
          "the run stops at the breakpoint on the call");
    Check(Pauses[1].Reason == luna::PauseReason::Step && Pauses[1].Line == 3 &&
              !Pauses[1].Frames.empty() && Pauses[1].Frames[0].Function == "add",
          "step in enters the called function");
    Check(Pauses[2].Reason == luna::PauseReason::Step && Pauses[2].Line == 4,
          "step over moves to the next line");
    Check(Pauses[3].Reason == luna::PauseReason::Step && Pauses[3].Line == 8 &&
              !Pauses[3].Frames.empty() &&
              Pauses[3].Frames[0].Function != "add",
          "step out returns to the caller");
    Check(Pauses[4].Reason == luna::PauseReason::Breakpoint &&
              Pauses[5].Reason == luna::PauseReason::Breakpoint,
          "continue runs to the next breakpoint");
  }
  Debug.ClearBreakpoints();

  // A breakpoint set after the chunk loaded, and one on a line with no code.
  Pauses.clear();
  luna::Chunk Loaded =
      F.State.Load("local x = 1\n\nx = x + 1\nreturn x", "later");
  const std::uint32_t Blank = Debug.SetBreakpoint("later", 2);
  Check(Loaded.Call().IsSuccess() && Pauses.size() == 1 && Pauses[0].Line == 3,
        "a breakpoint applies to a chunk already loaded, on its next line "
        "with code");
  Check(Debug.Breakpoints().size() == 1 &&
            Debug.Breakpoints()[0].ResolvedLine == 3,
        "the breakpoint reports the line it moved to");
  Debug.EnableBreakpoint(Blank, false);
  Pauses.clear();
  Check(Loaded.Call().IsSuccess() && Pauses.empty(),
        "a disabled breakpoint does not pause");
  Debug.ClearBreakpoints();

  // A pause asked for from another thread stops a busy loop.
  std::atomic<bool> Stopped{false};
  luna::PauseReason Why = luna::PauseReason::Breakpoint;
  std::string Where;
  Debug.SetPauseHandler([&](luna::PausedScript &Script) {
    Why = Script.Reason();
    Where = Script.Chunk();
    Stopped = true;
    return luna::ResumeAction::Continue;
  });
  F.State.Bindings().Register("stopped", [&Stopped] { return Stopped.load(); });
  std::thread Asker([&Debug] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    Debug.RequestPause();
  });
  const luna::ExecutionResult Spun = F.State.Execute(
      "local t = os.clock()\n"
      "while not stopped() and os.clock() - t < 5 do end",
      "spin");
  Asker.join();
  Check(Spun.IsSuccess() && Stopped && Why == luna::PauseReason::Pause &&
            Where == "spin",
        "RequestPause from another thread pauses a running loop");

  Debug.Detach();
  Check(!Debug.IsValid() && !F.State.Statistics().Debugging,
        "a debugger detaches");
  Check(F.State.Execute(Calc, "calc").IsSuccess(),
        "a script runs after the debugger is gone");
}

void TestTaskBudgets() {
  std::vector<std::string> Failures;
  luna::StateOptions Options;
  Options.OnTaskError = [&Failures](const luna::TaskFailure &Failure) {
    Failures.push_back(Failure.Error.Message());
  };
  luna::State State(Options);
  (void)luna::RegisterTaskLibrary(State.Bindings());

  luna::TaskBudget PerResume;
  PerResume.InstructionsPerResume = 1000;
  luna::TaskHandle Spinner = State.SpawnTask("while true do end", "spin", PerResume);
  Check(Spinner.Status() == luna::TaskStatus::Failed && Spinner.Error() &&
            Spinner.Error()->Category() == luna::ErrorCategory::Interrupted &&
            Spinner.Error()->Message().find("task instruction budget exhausted") !=
                std::string::npos,
        "a task over its per-resume instruction budget fails");
  Check(State.Execute("local x = 0 for i = 1, 100000 do x += 1 end").IsSuccess(),
        "a script without a budget is not limited by another's");

  luna::TaskBudget Total;
  Total.Instructions = 3000;
  luna::TaskHandle Slow = State.SpawnTask(
      "for i = 1, 100 do for j = 1, 100 do end wait(0) end", "slow", Total);
  Check(!Slow.IsDone(), "a budgeted task waits like any other");
  for (int Frame = 0; Frame < 100 && !Slow.IsDone(); ++Frame)
    State.Tick(0.0);
  Check(Slow.Status() == luna::TaskStatus::Failed,
        "a task over its lifetime instruction budget fails, across resumes");

  luna::TaskBudget Memory;
  Memory.MemoryBytes = 64 * 1024;
  luna::TaskHandle Hungry = State.SpawnTask(
      "local t = {} for i = 1, 1e6 do t[i] = {} end", "hungry", Memory);
  Check(Hungry.Status() == luna::TaskStatus::Failed &&
            Hungry.Error()->Message().find("task memory budget exhausted") !=
                std::string::npos,
        "a task over its memory budget fails");

  luna::TaskBudget Roomy;
  Roomy.MemoryBytes = 8u << 20;
  luna::TaskHandle Keeper = State.SpawnTask(
      "local keep = {} for i = 1, 200 do keep[i] = {i} end wait(10)", "keeper",
      Roomy);
  const std::optional<luna::TaskUsage> Used = State.UsageOf(Keeper.Id());
  Check(Used && Used->MemoryBytes > 200 * 16 && Used->Instructions > 200 &&
            Used->Resumes == 1,
        "a budgeted task reports what it has used");
  Check(!State.UsageOf(State.Spawn("wait(10)")).has_value(),
        "a task without a budget reports no usage");

  luna::TaskBudget Timed;
  Timed.TimePerResume = std::chrono::milliseconds(20);
  const luna::ExecutionResult Long = State.Execute(
      "local t = os.clock() while os.clock() - t < 5 do end", "long", Timed);
  Check(Long.IsInterrupted() &&
            Long.Message().find("task time budget exhausted") != std::string::npos,
        "Execute with a time budget stops a long resume");

  Failures.clear();
  luna::TaskBudget Shared;
  Shared.Instructions = 5000;
  (void)State.SpawnTask("task.spawn(function() while true do end end)",
                        "parent", Shared);
  Check(!Failures.empty() &&
            Failures[0].find("task instruction budget exhausted") !=
                std::string::npos,
        "a task a budgeted script spawns shares its budget");
  Failures.clear();
  luna::TaskBudget Alone = Shared;
  Alone.Inherit = false;
  (void)State.SpawnTask(
      "task.spawn(function() local x = 0 for i = 1, 100000 do x += 1 end end)",
      "parent", Alone);
  Check(Failures.empty(), "without Inherit a spawned task has no budget");

  const std::uint64_t Later = State.Spawn(
      "while true do wait(0) local x = 0 for i = 1, 200 do x += 1 end end");
  luna::TaskBudget Cap;
  Cap.Instructions = 1000;
  Check(State.SetTaskBudget(Later, Cap), "a running task takes a budget");
  for (int Frame = 0; Frame < 50; ++Frame)
    State.Tick(0.0);
  Check(!State.Track(Later).IsValid(),
        "a budget set on a running task stops it once spent");
  Check(!State.SetTaskBudget(987654, Cap), "an unknown task takes no budget");
  State.Cancel(Keeper.Id());
  Check(State.Execute("local x = 0 for i = 1, 1000 do x += i end").IsSuccess(),
        "scripts run once budgeted tasks are gone");
}

void TestModuleResolvers() {
  Fixture F;
  std::map<std::string, std::string> Sources;
  Sources["lib/util"] = "return { name = 'util' }";
  Sources["lib/main"] = "local u = require('./util') return { util = u }";
  Sources["lib/bad"] = "return require('./nope')";
  Sources["app"] = "return require('lib/main')";
  Check(F.State.SetModuleResolver(luna::MapResolver(Sources)).IsSuccess(),
        "a resolver installs require");
  Check(F.Run("local m = require('app') assert(m.util.name == 'util')"),
        "a relative name resolves against the module that asks");
  Check(F.Run("assert(require('lib/util') == require('lib/./util'))"),
        "two spellings of one module share it");
  Check(F.State.LoadedModules() ==
            std::vector<std::string>{"app", "lib/main", "lib/util"},
        "modules are cached by key");
  std::string Error;
  Check(!F.Run("require('lib/bad')", &Error) &&
            Error.find("module './nope' was not found from 'lib/bad'") !=
                std::string::npos,
        "a name that resolves to nothing names who asked");
  Check(!F.Run("require('../outside')"), "a name cannot leave the root");

  const std::filesystem::path Folder =
      std::filesystem::temp_directory_path() / "luna-resolver-test";
  std::error_code Ignored;
  std::filesystem::remove_all(Folder, Ignored);
  std::filesystem::create_directories(Folder / "ui");
  std::filesystem::create_directories(Folder / "shared");
  std::ofstream(Folder / "ui" / "init.luau")
      << "return { button = require('./button') }";
  std::ofstream(Folder / "ui" / "button.luau") << "return 'button'";
  std::ofstream(Folder / "shared" / "log.luau") << "return 'log'";
  std::ofstream(Folder / "main.luau") << "return require('@shared/log')";

  luna::State Files;
  luna::ModuleWatcher Watcher(Folder);
  Check(Files.SetModuleResolver(Watcher.Resolver({{"shared", "shared"}}))
            .IsSuccess(),
        "a watcher gives a directory resolver");
  Check(Files.Execute("assert(require('ui').button == 'button')\n"
                      "assert(require('main') == 'log')")
            .IsSuccess(),
        "an init module's relative names resolve in its folder, and aliases "
        "resolve");
  std::ofstream(Folder / "ui" / "button.luau") << "return 'new button'";
  std::filesystem::last_write_time(
      Folder / "ui" / "button.luau",
      std::filesystem::last_write_time(Folder / "ui" / "button.luau") +
          std::chrono::seconds(5));
  const std::vector<std::string> Changed = Watcher.Changed();
  Check(Changed == std::vector<std::string>{"ui/button"},
        "a watcher reports a changed module by key");
  Check(Files.ReloadModule("ui/button").IsSuccess() &&
            Files.Execute("assert(require('ui/button') == 'new button')")
                .IsSuccess(),
        "a module found by a resolver reloads by key");

  std::map<std::string, std::string> Overrides;
  Overrides["main"] = "return 'overridden'";
  luna::State Chained;
  (void)Chained.SetModuleResolver(luna::ChainResolvers(
      {luna::MapResolver(Overrides), luna::DirectoryResolver(Folder)}));
  Check(Chained.Execute("assert(require('main') == 'overridden')\n"
                        "assert(require('ui/button') == 'new button')")
            .IsSuccess(),
        "chained resolvers try each in turn");
  std::filesystem::remove_all(Folder, Ignored);

  luna::State Throwing;
  luna::ModuleResolver Broken;
  Broken.Resolve = [](std::string_view, std::string_view)
      -> std::optional<std::string> { throw std::runtime_error("offline"); };
  Broken.Load = [](std::string_view) -> std::optional<std::string> {
    return std::nullopt;
  };
  (void)Throwing.SetModuleResolver(Broken);
  const luna::ExecutionResult Failed = Throwing.Execute("require('x')");
  Check(!Failed.IsSuccess() &&
            Failed.Message().find("offline") != std::string::npos,
        "a resolver's exception becomes the script's error");
  Check(!Throwing.SetModuleResolver(luna::ModuleResolver{}).IsSuccess(),
        "a resolver needs both functions");
}

struct Widget {
  double Size = 1.0;
};
template <>
struct luna::detail::RegisteredClassTrait<Widget> : std::true_type {};

struct Gadget {
  double Value = 0.0;
};
template <>
struct luna::detail::RegisteredClassTrait<Gadget> : std::true_type {};

void TestObjectHandles() {
  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Widget> Widgets =
      Registry.RegisterClass<Widget>("Widget", luna::StableTypeKey("oh.Widget"));
  Widgets.Field("Size", &Widget::Size);
  Widgets.Commit();
  luna::ClassBuilder<Point> Points =
      Registry.RegisterClass<Point>("Point", luna::StableTypeKey("oh.Point"));
  Points.Field("X", &Point::X).Interned();
  Points.Commit();

  Widget First;
  Widget Second;
  luna::Handle<Widget> FirstHandle(&First);
  luna::Handle<Widget> SecondHandle(&Second);
  luna::Handle<Widget> Received;
  Registry.Register("first", [&FirstHandle] { return FirstHandle; });
  Registry.Register("second", [&SecondHandle] { return SecondHandle; });
  Registry.Register("none", [] { return luna::Handle<Widget>(); });
  Registry.Register("give", [&Received](luna::Handle<Widget> Given) {
    Received = Given;
    return Given.IsValid();
  });
  Registry.Register("plain", [&First] { return &First; });

  Check(F.Run("assert(first() == first() and first() ~= second())\n"
              "local seen = {} seen[first()] = true assert(seen[first()])\n"
              "assert(none() == nil)\n"
              "kept = first() kept.Size = 3"),
        "one handle is one instance to a script");
  Check(First.Size == 3.0, "a handle's instance reaches the object");
  Check(F.Run("assert(give(first()))") && Received == FirstHandle &&
            Received.Get() == &First,
        "a handle a script passes back is the host's handle");
  std::string Error;
  Check(!F.Run("give(plain())", &Error) &&
            Error.find("expected a handle") != std::string::npos,
        "an instance that is not a handle is refused");

  FirstHandle.Invalidate();
  Check(!F.Run("local s = kept.Size", &Error) &&
            Error.find("no longer available") != std::string::npos,
        "an invalidated handle's instance fails");
  Check(F.Run("assert(second().Size == 1)") && !FirstHandle.IsValid() &&
            FirstHandle.Get() == nullptr && SecondHandle.Get() == &Second,
        "invalidating one handle leaves the others");

  Point Shared{1.0, 2.0};
  auto Owned = std::make_shared<Point>(Point{4.0, 5.0});
  Registry.Register("point", [&Shared] { return &Shared; });
  Registry.Register("owned", [Owned] { return Owned; });
  Registry.Register("widget", [&Second] { return &Second; });
  Check(F.Run("assert(point() == point() and owned() == owned())\n"
              "assert(widget() ~= widget())"),
        "an interned class gives one instance per object; others do not");

  const std::string Body = F.State.Definitions();
  Check(Body.find("declare first: () -> Widget") != std::string::npos &&
            Body.find("declare give: (Widget) -> boolean") != std::string::npos,
        "a handle is declared as its class");
}

void TestSerialization() {
  luna::OwnedValue Value = luna::OwnedValue::Table();
  Value.Append(luna::OwnedValue(1.0));
  Value.Append(luna::OwnedValue::Text("two"));
  Value.Append(luna::OwnedValue(true));
  Value.SetField("name", luna::OwnedValue::Text("box"));
  luna::OwnedValue Inner = luna::OwnedValue::Table();
  Inner.SetField("depth", luna::OwnedValue(2.5));
  Value.SetField("inner", Inner);

  const luna::Outcome<std::string> Bytes = luna::Serialize(Value);
  Check(Bytes.IsSuccess() && Bytes.Value().substr(0, 2) == "LS",
        "a value serializes with a header");
  const luna::Outcome<luna::OwnedValue> Back = luna::Deserialize(Bytes.Value());
  Check(Back.IsSuccess() &&
            luna::ToJson(Back.Value()).Value() == luna::ToJson(Value).Value(),
        "a value comes back as it was");
  Check(luna::ToJson(Value).Value() ==
            R"({"1":1,"2":"two","3":true,"name":"box","inner":{"depth":2.5}})",
        "a mixed table is a JSON object");
  Check(!luna::Deserialize("nope").IsSuccess() &&
            !luna::Deserialize(Bytes.Value().substr(0, 6)).IsSuccess(),
        "data that is not a value is refused");
  std::string Overflow = luna::Serialize(luna::OwnedValue::Text("")).Value();
  Overflow.pop_back();
  Overflow.append(9, static_cast<char>(0x80));
  Overflow += static_cast<char>(2);
  Check(!luna::Deserialize(Overflow).IsSuccess(),
        "a string length that overflows a varint is refused");
  luna::SerializeOptions Limited;
  Limited.MaxDecodeBytes = Bytes.Value().size() - 1;
  Check(!luna::Deserialize(Bytes.Value(), Limited).IsSuccess(),
        "the decoder refuses input above its byte limit");
  ++Limited.MaxDecodeBytes;
  Check(luna::Deserialize(Bytes.Value(), Limited).IsSuccess(),
        "input at the decode byte limit is accepted");

  const luna::Outcome<luna::OwnedValue> Parsed =
      luna::FromJson(R"( {"a": [1, 2, {"b": null}], "s": "x\"yé"} )");
  Check(Parsed.IsSuccess() &&
            luna::ToJson(Parsed.Value()).Value() ==
                "{\"a\":[1,2,[]],\"s\":\"x\\\"y\xc3\xa9\"}",
        "JSON reads and writes back");
  Check(!luna::FromJson("{\"a\": }").IsSuccess() &&
            !luna::FromJson("[1, 2").IsSuccess() &&
            !luna::FromJson("1 2").IsSuccess(),
        "malformed JSON is refused");
  Check(!luna::ToJson(luna::OwnedValue(std::nan(""))).IsSuccess(),
        "NaN has no JSON form");
  Check(luna::ToJson(Value, true).Value().find("\n  \"name\": \"box\"") !=
            std::string::npos,
        "pretty JSON indents");

  Fixture F;
  luna::BindingRegistry Registry = F.State.Bindings();
  luna::ClassBuilder<Gadget> Gadgets =
      Registry.RegisterClass<Gadget>("Gadget", luna::StableTypeKey("se.Gadget"));
  Gadgets.Factory("new", [](double Value) {
    return std::make_shared<Gadget>(Gadget{Value});
  });
  Gadgets.Field("Value", &Gadget::Value);
  Gadgets.Commit();
  luna::SerializeOptions Options;
  Options.EncodeInstance = [](const luna::OwnedValue::InstanceRef &Ref)
      -> std::optional<std::string> {
    if (Ref.ClassName != "Gadget" || !Ref.Object)
      return std::nullopt;
    return std::to_string(static_cast<const Gadget *>(Ref.Object.get())->Value);
  };
  Options.DecodeInstance = [](std::string_view ClassName, std::string_view Text)
      -> std::optional<luna::OwnedValue> {
    if (ClassName != "Gadget")
      return std::nullopt;
    return luna::OwnedValue::Instance<Gadget>(
        std::make_shared<Gadget>(Gadget{std::stod(std::string(Text))}));
  };
  Check(luna::RegisterSerialization(Registry, Options).IsSuccess(),
        "the serialize library registers");
  Check(F.Run("local t = {1, 2, nil, 4, x = 'y', [10] = 'ten', [true] = false,\n"
              "  nested = {a = {b = 1}}}\n"
              "local u = serialize.decode(serialize.encode(t))\n"
              "assert(u[1] == 1 and u[2] == 2 and u[4] == 4 and u.x == 'y')\n"
              "assert(u[10] == 'ten' and u[true] == false and u.nested.a.b == 1)"),
        "a script's table survives encode and decode, number keys included");
  Check(F.Run("local s = {} local t = {a = s, b = s}\n"
              "local u = serialize.decode(serialize.encode(t))\n"
              "assert(type(u.a) == 'table' and type(u.b) == 'table')"),
        "a table reached twice is not a cycle");
  Check(F.Run("local t = {} t.self = t\n"
              "local ok, e = pcall(serialize.encode, t)\n"
              "assert(not ok and e:find('contains itself'))"),
        "a table that contains itself is refused");
  Check(F.Run("assert(not pcall(serialize.encode, print))"),
        "a function cannot be encoded");
  Check(F.Run("local g = serialize.decode(serialize.encode(Gadget.new(5)))\n"
              "assert(g.Value == 5)"),
        "an instance round-trips through the options' hooks");
  Check(F.Run("assert(serialize.tojson({1, 2, 3}) == '[1,2,3]')\n"
              "local v = serialize.fromjson('{\"k\": [true, false]}')\n"
              "assert(v.k[1] == true and v.k[2] == false)\n"
              "assert(not pcall(serialize.decode, 'junk'))"),
        "scripts read and write JSON");
}

void TestSchedulerLimits() {
  luna::StateOptions Options;
  Options.MaxPendingTasks = 3;
  Options.MaxResumesPerTick = 1;
  luna::State State(Options);
  (void)luna::RegisterTaskLibrary(State.Bindings());

  luna::TaskHandle First = State.SpawnTask("while true do wait(0) end");
  luna::TaskHandle Second = State.SpawnTask("wait(0) return 2");
  luna::TaskHandle Third = State.SpawnTask("wait(0) return 3");
  Check(State.PendingTasks() == 3 &&
            State.SpawnTask("return 4").Status() == luna::TaskStatus::Failed &&
            !State.Execute("return 4").IsSuccess(),
        "a full scheduler refuses new tasks");
  State.Tick(0);
  Check(!Second.IsDone() && !Third.IsDone(), "Tick resumes one due task");
  State.Tick(0);
  Check(Second.IsDone() && !Third.IsDone(),
        "the next tick reaches the second task");
  State.Tick(0);
  Check(Third.IsDone(), "a repeating task does not starve later tasks");
  Check(First.Cancel() && State.Execute("return 4").IsSuccess(),
        "ending a task makes room for another");

  luna::StateOptions One;
  One.MaxPendingTasks = 1;
  luna::State Limited(One);
  (void)luna::RegisterTaskLibrary(Limited.Bindings());
  Check(Limited.Execute("assert(task.defer(function() end) == 0)\n"
                        "local ok = pcall(coroutine.wrap(function() wait(0) end))\n"
                        "assert(not ok)")
            .IsSuccess() &&
            Limited.PendingTasks() == 0,
        "scripts cannot bypass the task limit by making coroutines");
}

void TestSchedulerCorrections() {
  {
    luna::State S;
    (void)luna::RegisterTaskLibrary(S.Bindings());
    (void)S.SetModuleLoader([](std::string_view) -> std::optional<std::string> {
      return "wait(1) return 42";
    });
    luna::TaskHandle First = S.SpawnTask("return require('module')");
    Check(!First.IsDone() && First.Cancel(),
          "a suspended module loader can be cancelled");
    luna::TaskHandle Again = S.SpawnTask("return require('module')");
    S.Tick(1.0);
    Check(Again.Status() == luna::TaskStatus::Succeeded &&
              Again.Results().At(0).AsNumber() == 42.0,
          "cancelling a loader releases its module for the next require");
  }

  {
    luna::State S;
    static int Key = 0;
    S.Bindings().Register("park", [] { luna::WaitForSignal(&Key); });
    luna::TaskHandle Task = S.SpawnTask("park()");
    S.Wake(&Key, [](void *) -> int {
      throw std::runtime_error("wake failure");
    });
    S.Tick(0.0);
    Check(Task.Status() == luna::TaskStatus::Failed && Task.Error() &&
              Task.Error()->Message().find("wake failure") !=
                  std::string::npos && S.Reset(),
          "a throwing wake becomes a failed task and leaves Reset usable");
  }

  {
    luna::TaskHandle Orphan;
    {
      luna::State S;
      (void)luna::RegisterTaskLibrary(S.Bindings());
      Orphan = S.SpawnTask("wait(100)");
    }
    Check(Orphan.IsDone() &&
              Orphan.Status() == luna::TaskStatus::Cancelled &&
              Orphan.Error() != nullptr,
          "a task handle notices when its state has gone");
  }

  {
    luna::State S;
    (void)luna::RegisterTaskLibrary(S.Bindings());
    static int Key = 0;
    S.Bindings().Register("park", [] { luna::WaitForSignal(&Key); });
    S.Bindings().Register("wake", [&S] { S.Wake(&Key); });
    luna::TaskHandle Waiter = S.SpawnTask("park() return 42");
    (void)S.SpawnTask("wait(1) wake()");
    const luna::ExecutionResult Done =
        S.Await(Waiter, std::chrono::milliseconds(50));
    Check(Done.IsSuccess() && !Done.IsPending() &&
              Waiter.Results().At(0).AsNumber() == 42.0,
          "Await runs the scheduled task that wakes its target");
  }

  {
    luna::State S;
    (void)luna::RegisterTaskLibrary(S.Bindings());
    static int Key = 0;
    S.Bindings().Register("park", [] { luna::WaitForSignal(&Key); });
    luna::TaskHandle Waiter = S.SpawnTask("park()");
    luna::TaskHandle Spinner =
        S.SpawnTask("while true do wait(0) end");
    Check(S.Await(Waiter).IsPending() && !Waiter.IsDone() &&
              Spinner.Status() == luna::TaskStatus::Running,
          "Await returns pending even if another task runs forever");
  }

  {
    luna::State S;
    (void)luna::RegisterTaskLibrary(S.Bindings());
    luna::TaskHandle Later = S.SpawnTask("wait(1) return 42");
    S.Tick(std::numeric_limits<double>::infinity());
    Check(!Later.IsDone() && S.Statistics().Clock == 0.0,
          "an infinite tick cannot corrupt the scheduler clock");
    S.Tick(1.0);
    Check(Later.IsDone(), "a valid tick still resumes the task");
  }

  {
    luna::State S;
    (void)luna::RegisterTaskLibrary(S.Bindings());
    S.Bindings().Register("cancel", [&S](double Id) {
      return S.Cancel(static_cast<std::uint64_t>(Id));
    });
    luna::TaskHandle Running =
        S.SpawnTask("wait(1) cancelled = cancel(id) finished = true");
    (void)S.Set("id", static_cast<double>(Running.Id()));
    S.Tick(1.0);
    Check(Running.Status() == luna::TaskStatus::Succeeded &&
              S.Get<bool>("cancelled").ValueOr(true) == false &&
              S.Get<bool>("finished").ValueOr(false),
          "a running task cannot be cancelled out from under itself");
  }
}

template <class F>
auto RunWithBudgetWatchdog(luna::State &S, F &&Call, bool &TimedOut) {
  std::mutex Lock;
  std::condition_variable Wake;
  bool Finished = false;
  std::thread Watchdog([&] {
    std::unique_lock<std::mutex> Guard(Lock);
    if (!Wake.wait_for(Guard, std::chrono::seconds(2),
                       [&] { return Finished; })) {
      TimedOut = true;
      S.RequestInterrupt("instruction-budget watchdog");
    }
  });
  auto Result = Call();
  {
    std::lock_guard<std::mutex> Guard(Lock);
    Finished = true;
  }
  Wake.notify_one();
  Watchdog.join();
  return Result;
}

void TestRegistrationAndValueCorrections() {
  {
    luna::State S;
    luna::BindingRegistry Registry = S.Bindings();
    bool InnerSucceeded = true;
    luna::NamespaceBuilder Batch = Registry.BeginBatch();
    Batch.RegisterConstant("before", luna::OwnedValue(1));
    Batch.RegisterValue("nested", [&] {
      InnerSucceeded =
          Registry.Register("inner", [] { return 42; }).IsSuccess();
      return 2;
    });
    Batch.RegisterValue("fail", []() -> int {
      throw std::runtime_error("the factory failed");
    });
    const luna::RegistrationResult Committed = Batch.Commit();
    Check(!Committed.IsSuccess() && !InnerSucceeded &&
              S.Execute("assert(before == nil and nested == nil "
                        "and inner == nil)").IsSuccess(),
          "nested registration cannot destroy the outer transaction's undo");
  }

  {
    luna::State S;
    S.Bindings().Register("reset", [&S] { return S.Reset(); });
    Check(S.Execute("function resetme() return reset() end").IsSuccess() &&
              S.Call<bool>("resetme").ValueOr(true) == false,
          "Reset is refused while a host call is running");
  }

  {
    luna::StateOptions Options;
    Options.InstructionBudget = 30;
    luna::State S(Options);
    Check(S.Execute("function expensive() local x = 0 "
                    "for i = 1, 1000 do x += i end return x end")
              .IsSuccess() &&
              !S.Call<double>("expensive").IsSuccess(),
          "a host call respects the state's instruction budget");
  }

  {
    luna::StateOptions Options;
    Options.InstructionBudget = 100000;
    luna::State S(Options);
    luna::Delegate<void()> Handler;
    S.Bindings().Register("hold", [&](luna::Delegate<void()> Fn) {
      Handler = std::move(Fn);
    });
    Check(S.Execute("runaway = true "
                    "hold(function() "
                    "if runaway then while true do end end "
                    "local sum = 0 for i = 1, 250 do sum += i end end)")
              .IsSuccess(),
          "a budgeted delegate can be captured");

    bool TimedOut = false;
    const auto Failed = RunWithBudgetWatchdog(
        S, [&] { return Handler.Invoke(); }, TimedOut);
    Check(!TimedOut && !Failed.IsSuccess() &&
              Failed.Diagnostic().find("instruction budget exhausted") !=
                  std::string::npos,
          "a runaway Invoke reports the instruction budget, not the watchdog");
    Check(!S.IsInterruptPending(),
          "a budgeted Invoke clears its own stop after returning");
    Check(S.Set("runaway", false).IsSuccess() && Handler.Invoke().IsSuccess(),
          "the same delegate and state work after exhausting a budget");

    int Invoked = 0;
    for (; Invoked < 600; ++Invoked)
      if (!Handler.Invoke().IsSuccess())
        break;
    Check(Invoked == 600,
          "separate short Invokes each get a fresh instruction budget");

    S.RequestInterrupt("external stop");
    const auto Interrupted = Handler.Invoke();
    Check(!Interrupted.IsSuccess() &&
              Interrupted.Diagnostic().find("external stop") !=
                  std::string::npos &&
              S.IsInterruptPending(),
          "Invoke preserves a pending host RequestInterrupt");
    S.ClearInterrupt();
    Check(Handler.Invoke().IsSuccess(),
          "Invoke succeeds after a host interrupt is cleared");
  }

  {
    luna::StateOptions Options;
    Options.InstructionBudget = 120;
    luna::State S(Options);
    luna::Delegate<void()> Inner;
    S.Bindings().Register("hold", [&](luna::Delegate<void()> Fn) {
      Inner = std::move(Fn);
    });
    S.Bindings().Register("invoke", [&] {
      const auto Result = Inner.Invoke();
      if (!Result.IsSuccess())
        throw std::runtime_error(Result.Diagnostic());
    });
    Check(S.Execute("hold(function() local sum = 0 "
                    "for i = 1, 20 do sum += i end end) "
                    "function nestedInvoke() while true do invoke() end end")
              .IsSuccess(),
          "a nested Invoke budget fixture compiles");
    bool TimedOut = false;
    const auto Result = RunWithBudgetWatchdog(
        S, [&] { return S.Execute("nestedInvoke()"); }, TimedOut);
    Check(!TimedOut && Result.IsInterrupted() && Result.Diagnostic() &&
              Result.Diagnostic()->Message().find("instruction budget exhausted") !=
                  std::string::npos,
          "an outer task cannot reset its budget through nested Invoke");
  }

  {
    luna::StateOptions Options;
    Options.InstructionBudget = 120;
    luna::State S(Options);
    S.Bindings().Register("callInner", [&] {
      const auto Result = S.Call<double>("inner");
      if (!Result.IsSuccess())
        throw std::runtime_error(Result.Message());
    });
    Check(S.Execute("function inner() local sum = 0 "
                    "for i = 1, 20 do sum += i end return sum end "
                    "function nestedCall() while true do callInner() end end")
              .IsSuccess(),
          "a nested State::Call budget fixture compiles");
    bool TimedOut = false;
    const auto Result = RunWithBudgetWatchdog(
        S, [&] { return S.Call<void>("nestedCall"); }, TimedOut);
    Check(!TimedOut && !Result.IsSuccess() && Result.Diagnostic() &&
              Result.Diagnostic()->Message().find("instruction budget exhausted") !=
                  std::string::npos,
          "an outer script cannot reset its budget through nested State::Call");
  }

  {
    luna::State S;
    luna::Delegate<void()> Inner;
    S.Bindings().Register("hold", [&](luna::Delegate<void()> Fn) {
      Inner = std::move(Fn);
    });
    S.Bindings().Register("invoke", [&] {
      const auto Result = Inner.Invoke();
      if (!Result.IsSuccess())
        throw std::runtime_error(Result.Diagnostic());
    });
    Check(S.Execute("hold(function() local sum = 0 "
                    "for i = 1, 1000 do sum += i end end)")
              .IsSuccess(),
          "a task-budgeted nested delegate is captured");
    luna::TaskBudget Budget;
    Budget.InstructionsPerResume = 100;
    const auto Task = S.SpawnTask("invoke()", "budgeted-invoke", Budget);
    Check(Task.Status() == luna::TaskStatus::Failed && Task.Error() &&
              Task.Error()->Message().find("task instruction budget exhausted") !=
                  std::string::npos,
          "nested Invoke still charges the running task budget");
  }

  {
    luna::StateOptions Options;
    Options.InstructionBudget = 100000;
    luna::State S(Options);
    luna::Delegate<double()> Number;
    luna::Delegate<void()> Thrower;
    S.Bindings().Register("hold", [&](luna::Delegate<double()> Fn,
                                       luna::Delegate<void()> Bad) {
      Number = std::move(Fn);
      Thrower = std::move(Bad);
    });
    Check(S.Execute("runaway = true "
                    "hold(function() if runaway then while true do end end "
                    "return 17 end, function() error('expected handler error') end)")
              .IsSuccess(),
          "a non-void and throwing delegate can be captured");
    bool TimedOut = false;
    const auto Failed = RunWithBudgetWatchdog(
        S, [&] { return Number.Invoke(); }, TimedOut);
    Check(!TimedOut && !Failed.IsSuccess() &&
              Failed.Diagnostic().find("instruction budget exhausted") !=
                  std::string::npos,
          "a non-void Invoke is subject to the instruction budget");
    Check(S.Set("runaway", false).IsSuccess() &&
              Number.Invoke().ValueOr(-1.0) == 17.0,
          "a non-void Invoke restores its budget after failure");
    const auto Threw = Thrower.Invoke();
    Check(!Threw.IsSuccess() &&
              Threw.Diagnostic().find("expected handler error") !=
                  std::string::npos &&
              Number.Invoke().ValueOr(-1.0) == 17.0,
          "an ordinary delegate exception restores the host call budget");
  }

  {
    luna::OwnedValue Table = luna::OwnedValue::Table();
    Table.SetField("x", 1).SetField("x", 2);
    const luna::Outcome<std::string> Text = luna::ToJson(Table);
    Check(Table.FieldCount() == 1 && Table.Field("x").AsNumber() == 2.0 &&
              Text.IsSuccess() && Text.Value() == R"({"x":2})",
          "setting a named field again replaces its previous value");
    const luna::Outcome<luna::OwnedValue> Parsed =
        luna::FromJson(R"({"x":1,"x":2})");
    Check(Parsed.IsSuccess() &&
              Parsed.Value().Field("x").AsNumber() == 2.0 &&
              Parsed.Value().FieldCount() == 1,
          "duplicate JSON properties take their final value");
  }

  {
    luna::State S;
    Check(S.Execute("function precision() "
                    "return {[1.000000000000001] = 1, "
                    "[1.000000000000002] = 2} end").IsSuccess(),
          "numeric key precision fixture compiles");
    const luna::Outcome<luna::OwnedValue> Table =
        S.Call<luna::OwnedValue>("precision");
    Check(Table.IsSuccess() && Table.Value().KeyCount() == 2,
          "nearby numeric keys retain their identity when copied out");
  }

  {
    for (const char *Text :
         {"01", "1.", ".1", "1e999", "1e", "1e+", "-",
          R"("\uD800")", R"("\uDC00")",
          R"("\uD800\u0041")"}) {
      Check(!luna::FromJson(Text).IsSuccess(),
            "a malformed JSON number or surrogate is refused");
    }
    Check(luna::FromJson(R"("\uD834\uDD1E")").IsSuccess(),
          "a valid JSON surrogate pair is accepted");

    std::string Invalid = "\"";
    Invalid += static_cast<char>(0xC0);
    Invalid += static_cast<char>(0x80);
    Invalid += "\"";
    Check(!luna::FromJson(Invalid).IsSuccess() &&
              !luna::ToJson(luna::OwnedValue::Text(
                   std::string_view(Invalid.data() + 1, 2))).IsSuccess(),
          "invalid UTF-8 is refused on JSON input and output");
  }

  {
    luna::State S;
    S.Bindings().Register("narrow", [](float Value) { return double(Value); });
    Check(!S.Execute("narrow(1e300)").IsSuccess() &&
              S.Execute("assert(narrow(1.5) == 1.5)").IsSuccess(),
          "finite numbers too large for float are rejected");
  }

  {
    enum class Sample : std::int64_t { One = 1 };
    luna::State S;
    luna::BindingRegistry Registry = S.Bindings();
    const luna::RegistrationResult Forward =
        Registry.RegisterEnum<Sample>("Aliases")
            .Value("One", Sample::One)
            .Alias("First", "Second")
            .Alias("Second", "One")
            .Commit();
    Check(Forward.IsSuccess() &&
              S.Execute("assert(Aliases.First == Aliases.Second "
                        "and Aliases.Second == Aliases.One)").IsSuccess(),
          "enum aliases can refer to aliases declared later");
    const luna::RegistrationResult Cycle =
        Registry.RegisterEnum<Sample>("Cycle")
            .Value("One", Sample::One)
            .Alias("A", "B")
            .Alias("B", "A")
            .Commit();
    Check(!Cycle.IsSuccess() &&
              S.Execute("assert(Cycle == nil)").IsSuccess(),
          "cyclic enum aliases fail registration atomically");
  }
}

void TestSignalAndOwnershipCorrections() {
  {
    luna::Connection After;
    {
      luna::Signal<void()> Signal;
      luna::Connection First = Signal.Connect([] {});
      luna::Connection Copy = First;
      First.Disconnect();
      Check(!Copy.Connected() && Signal.HandlerCount() == 0,
            "copies share the same connection's disconnected state");
      After = Signal.Connect([] {});
      Signal.Clear();
      Check(!After.Connected(), "clearing a signal invalidates its connections");
      After = Signal.Connect([] {});
    }
    Check(!After.Connected(), "a connection knows its signal was destroyed");
    After.Disconnect();
  }

  {
    luna::ScriptSignal Signal("changed");
    std::weak_ptr<int> Weak;
    {
      auto Value = std::make_shared<int>(42);
      Weak = Value;
      luna::ScriptConnection Connection = Signal.Connect(
          [Value](const luna::ValuePack &) {}, false);
      Value.reset();
      Connection.Disconnect();
    }
    Check(Weak.expired() && Signal.ConnectionCount() == 0,
          "disconnecting a script signal releases its captures immediately");
  }

  {
    luna::State S;
    luna::Signal<void(const std::string &)> Signal;
    Signal.Attach(S);
    S.Bindings().Register("park", [&Signal] {
      luna::WaitForSignal(&Signal);
    });
    luna::TaskHandle Task = S.SpawnTask("return park()");
    std::string Value = "original";
    Signal.Fire(Value);
    Value = "changed";
    S.Tick(0.0);
    Check(Task.IsDone() && Task.Results().At(0).AsString() == "original",
          "a signal copies reference arguments until waiters resume");
  }

  {
    luna::State S;
    luna::BindingRegistry Registry = S.Bindings();
    (void)Registry.RegisterClass<Gadget>("Gadget")
        .Interned()
        .Field("Value", &Gadget::Value)
        .Commit();
    auto Object = std::make_shared<Gadget>(Gadget{7});
    std::weak_ptr<Gadget> Weak = Object;
    Registry.Register("borrow", [&Object] { return Object.get(); });
    Registry.Register("share", [&Object] { return Object; });
    Check(S.Execute("a = borrow() b = share() assert(a == b)").IsSuccess(),
          "interning keeps one instance when ownership changes");
    Object.reset();
    Check(!Weak.expired() &&
              S.Execute("assert(a.Value == 7 and b.Value == 7)").IsSuccess(),
          "an interned borrowed instance retains later shared ownership");
  }

  {
    luna::State S;
    luna::BindingRegistry Registry = S.Bindings();
    (void)Registry.RegisterClass<Gadget>("Gadget")
        .Field("Value", &Gadget::Value)
        .Commit();
    Gadget Object{42};
    luna::Handle<Gadget> Handle(&Object);
    Registry.Register("handle", [Handle] { return Handle; });
    Registry.Register("read", [](luna::Handle<Gadget> Input) {
      return Input->Value;
    });
    Check(S.Execute("assert(read(handle()) == 42)").IsSuccess(),
          "a valid handle is accepted as a bound parameter");
    Handle.Invalidate();
    Check(!S.Execute("read(handle())").IsSuccess(),
          "a revoked handle is refused as a bound parameter");
  }
}

void TestAuditRuntimeFixes() {
  {
    luna::State S;
    luna::BindingRegistry Registry = S.Bindings();
    enum class Item { One = 1 };
    Check(Registry.RegisterEnum<Item>("Items")
              .Value("One", Item::One)
              .AsObjects()
              .Commit()
              .IsSuccess() &&
              Registry.RegisterClass<Gadget>("Gadget")
                  .Field("Value", &Gadget::Value)
                  .Commit()
                  .IsSuccess(),
          "foreign userdata fixture registers");
    Registry.Register("read", [](Gadget &Value) { return Value.Value; });
    Check(!S.Execute("read(Items.One)").IsSuccess(),
          "short foreign userdata is refused without reading its object header");
  }

  {
    luna::StateOptions Settings;
    Settings.Sandbox = true;
    Settings.IsolateGlobals = true;
    luna::State S(Settings);
    bool NestedRan = false;
    Check(S.Bindings()
              .RegisterValue("name", [&] {
                NestedRan = S.Execute("math.extra = 123").IsSuccess();
                return 42;
              })
              .IsSuccess() &&
              !NestedRan &&
              S.Execute("assert(math.extra == nil)").IsSuccess(),
          "a registration factory cannot execute a script during unlock");
  }

  {
    luna::TaskHandle Saved;
    int Done = 0;
    {
      luna::State S;
      (void)luna::RegisterTaskLibrary(S.Bindings());
      Saved = S.SpawnTask("wait(100)");
      Saved.OnDone([&Done](const luna::TaskHandle &Ended) {
        if (Ended.Status() == luna::TaskStatus::Cancelled)
          ++Done;
      });
    }
    Check(Done == 1 && Saved.IsDone() &&
              Saved.Status() == luna::TaskStatus::Cancelled,
          "state destruction settles outstanding task callbacks");
  }

  {
    luna::State S;
    (void)luna::RegisterTaskLibrary(S.Bindings());
    static int Key = 0;
    S.Bindings().Register("park", [] { luna::WaitForSignal(&Key); });
    S.Bindings().Register("wake", [&S] { S.Wake(&Key); });
    luna::TaskHandle Waiter = S.SpawnTask("park() return 42");
    (void)S.SpawnTask("for i = 1, 80 do wait(0) end wake()");
    const luna::ExecutionResult Done =
        S.Await(Waiter, std::chrono::milliseconds(500));
    Check(Done.IsSuccess() && Waiter.IsDone() &&
              Waiter.Results().At(0).AsNumber() == 42.0,
          "Await continues past 64 other task yields before timing out");
  }

  {
    luna::StateOptions Settings;
    Settings.InstructionBudget = 30;
    Settings.MaxSynchronousResumes = 12;
    luna::State S(Settings);
    (void)luna::RegisterTaskLibrary(S.Bindings());
    Check(!S.Execute("while true do wait(0) end").IsSuccess() &&
              S.PendingTasks() == 0,
          "a synchronous infinite yield loop hits the total resume limit");
    const luna::ExecutionResult Infinite =
        S.Execute("wait(math.huge) return 42");
    Check(!Infinite.IsSuccess() && std::isfinite(S.Statistics().Clock),
          "an infinite wait cannot corrupt the virtual clock");
    S.Tick(1e308);
    const double Before = S.Statistics().Clock;
    S.Tick(1e308);
    Check(std::isfinite(Before) && S.Statistics().Clock == Before,
          "an overflowing finite tick is ignored");
  }

  {
    luna::ModuleResolver First;
    First.Resolve = [](std::string_view, std::string_view)
        -> std::optional<std::string> { return std::nullopt; };
    First.Load = [](std::string_view Key) -> std::optional<std::string> {
      return Key == "shared" ? std::optional<std::string>("return 111")
                               : std::nullopt;
    };
    luna::ModuleResolver Second;
    Second.Resolve = [](std::string_view Name, std::string_view)
        -> std::optional<std::string> {
      return Name == "shared" ? std::optional<std::string>("shared")
                                : std::nullopt;
    };
    Second.Load = [](std::string_view Key) -> std::optional<std::string> {
      return Key == "shared" ? std::optional<std::string>("return 222")
                               : std::nullopt;
    };
    luna::State S;
    Check(S.SetModuleResolver(
               luna::ChainResolvers({std::move(First), std::move(Second)}))
              .IsSuccess() &&
              S.Execute("assert(require('shared') == 222)").IsSuccess(),
          "a chained resolver loads only from the resolver that claimed a key");
  }

  {
    luna::State S;
    std::string Invalid("value\0extra", 11);
    Check(!S.Bindings().Register(Invalid, [] { return 1; }).IsSuccess() &&
              !S.Get<double>(Invalid).IsSuccess(),
          "embedded NUL characters cannot truncate registration or host paths");
  }
}

void TestAuditDataFixes() {
  {
    luna::State S;
    luna::BindingRegistry Registry = S.Bindings();
    Check(Registry.RegisterClass<VirtualRoot>("VirtualRoot")
              .Field("Value", &VirtualRoot::Value)
              .Commit()
              .IsSuccess() &&
              Registry.RegisterClass<VirtualChild>("VirtualChild")
                  .BaseOf<VirtualRoot>("VirtualRoot")
                  .Factory("new", [] { return std::make_shared<VirtualChild>(); })
                  .Commit()
                  .IsSuccess(),
          "a virtual base class registers without invalid pointer arithmetic");
    Registry.Register("readVirtual", [](VirtualRoot &Base) {
      return Base.Value;
    });
    Check(S.Execute("assert(readVirtual(VirtualChild.new()) == 17)").IsSuccess(),
          "a virtual base parameter receives the actual adjusted pointer");
  }

  {
    luna::State S;
    (void)S.Execute("function keys() return {[42] = 'number', "
                    "['42'] = 'string', [true] = 'bool', "
                    "['true'] = 'text'} end");
    const luna::Outcome<luna::OwnedValue> Taken =
        S.Call<luna::OwnedValue>("keys");
    Check(Taken.IsSuccess() && Taken.Value().FieldCount() == 2 &&
              Taken.Value().KeyCount() == 2,
          "number, boolean and string keys remain distinct in OwnedValue");
    if (Taken) {
      const luna::Outcome<std::string> Encoded =
          luna::Serialize(Taken.Value());
      const luna::Outcome<luna::OwnedValue> Decoded =
          Encoded ? luna::Deserialize(Encoded.Value())
                  : luna::Outcome<luna::OwnedValue>(
                        luna::ErrorDiagnostic(luna::ErrorCategory::Runtime,
                                              "encode failed"));
      Check(Decoded.IsSuccess() && Decoded.Value().KeyCount() == 2 &&
                S.Set("roundtrip", Decoded.Value()).IsSuccess() &&
                S.Execute("assert(roundtrip[42] == 'number' and "
                          "roundtrip['42'] == 'string' and "
                          "roundtrip[true] == 'bool' and "
                          "roundtrip['true'] == 'text')").IsSuccess(),
            "typed table keys survive owned binary serialization and back");
      Check(!luna::ToJson(Taken.Value()).IsSuccess(),
            "JSON refuses table keys that collide after string conversion");
    }
  }

  {
    luna::SerializeOptions Limits;
    Limits.MaxJsonBytes = 4;
    Limits.MaxJsonElements = 2;
    Check(!luna::FromJson("[1,2]", Limits).IsSuccess(),
          "JSON input byte limits are enforced");
    Limits.MaxJsonBytes = 8;
    Check(!luna::FromJson("[1,2]", Limits).IsSuccess(),
          "JSON total element limits are enforced");
    Limits.MaxJsonElements = 3;
    Check(luna::FromJson("[1,2]", Limits).IsSuccess(),
          "JSON input exactly at its element limit is allowed");

    luna::State S;
    Check(luna::RegisterSerialization(S.Bindings()).IsSuccess() &&
              S.Execute("function nulkey() "
                        "return serialize.tojson({[string.char(97,0,98)] = 7}) "
                        "end").IsSuccess(),
          "JSON NUL key fixture compiles");
    const luna::Outcome<std::string> Text = S.Call<std::string>("nulkey");
    Check(Text.IsSuccess() &&
              Text.Value().find("a\\u0000b") != std::string::npos,
          "script JSON preserves embedded NUL key characters");
  }

  {
    luna::State S;
    static int Key = 0;
    S.Bindings().Register("park", [] { luna::WaitForSignal(&Key); });
    std::vector<luna::TaskHandle> Waiters;
    for (int Index = 0; Index < 128; ++Index)
      Waiters.push_back(S.SpawnTask("park() return 1"));
    Check(S.HasWaiters(&Key), "many waiters can share one signal key");
    S.Wake(&Key);
    S.Tick(0);
    const bool AllDone = std::all_of(
        Waiters.begin(), Waiters.end(),
        [](const luna::TaskHandle &Task) { return Task.IsDone(); });
    Check(AllDone && !S.HasWaiters(&Key),
          "indexed wakes resume all waiters and clear the wait counts");
  }
}

void TestFurtherHardening() {
  {
    std::string Bad("LS", 2);
    for (unsigned char Byte : {1, 5, 0, 1, 3})
      Bad += static_cast<char>(Byte);
    Bad.append(6, '\0');
    Bad += static_cast<char>(0xF8);
    Bad += static_cast<char>(0x7F);
    Bad += '\0';

    bool Returned = false;
    try {
      Returned = !luna::Deserialize(Bad).IsSuccess();
    } catch (...) {
    }
    Check(Returned, "a binary NaN table key returns an error without throwing");

    luna::State S;
    (void)luna::RegisterSerialization(S.Bindings());
    Check(S.Set("bad", Bad).IsSuccess() &&
              S.Execute("assert(not pcall(serialize.decode, bad))").IsSuccess(),
          "a binary NaN table key is rejected in Luau as well");
  }

  {
    const char *Original = std::setlocale(LC_NUMERIC, nullptr);
    const std::string Before = Original ? Original : "C";
    const char *German = std::setlocale(LC_NUMERIC, "German_Germany.1252");
    if (!German)
      German = std::setlocale(LC_NUMERIC, "de-DE");
    const luna::Outcome<std::string> Written =
        luna::ToJson(luna::OwnedValue::Number(1.5));
    const luna::Outcome<luna::OwnedValue> Read = luna::FromJson("1.5");
    const std::optional<std::string> Text =
        luna::OwnedValue::Number(1.5).ToText();
    std::setlocale(LC_NUMERIC, Before.c_str());
    Check(Written.IsSuccess() && Written.Value() == "1.5" &&
              Read.IsSuccess() && Read.Value().AsNumber() == 1.5 &&
              Text && *Text == "1.5",
          "JSON and number text ignore the current numeric locale");
  }

  {
    const std::string Folder(300, 'a');
    std::map<std::string, std::string> Sources;
    Sources[Folder + "/entry"] = "return require('./util')";
    Sources[Folder + "/util"] = "return 42";
    luna::State S;
    Check(S.SetModuleResolver(luna::MapResolver(std::move(Sources)))
              .IsSuccess() &&
              S.Execute("assert(require('" + Folder +
                        "/entry') == 42)").IsSuccess(),
          "relative module imports use the complete chunk source name");
  }

  {
    luna::StateOptions Options;
    Options.MaxSynchronousResumes = 10;
    luna::State S(Options);
    (void)luna::RegisterTaskLibrary(S.Bindings());
    S.Bindings().Register("cancel", [&S](double Id) {
      return S.Cancel(static_cast<std::uint64_t>(Id));
    });
    luna::TaskHandle Canceller =
        S.SpawnTask("wait(1) cancelled = cancel(target_id)");
    (void)S.Set("target_id", static_cast<double>(Canceller.Id() + 1));
    const luna::ExecutionResult Result =
        S.Execute("wait(2) finished = true");
    Check(!Result.IsSuccess() &&
              Result.Message().find("cancelled") != std::string::npos &&
              S.Get<bool>("cancelled").ValueOr(false) &&
              !S.Get<bool>("finished").ValueOr(false),
          "a cancelled synchronous task reports cancellation, not exhaustion");
  }

  {
    luna::StateOptions Options;
    Options.MaxSynchronousResumes = 1;
    luna::State S(Options);
    (void)luna::RegisterTaskLibrary(S.Bindings());
    (void)S.SpawnTask("count = 0 "
                      "local function job() count += 1 "
                      "if count < 100 then task.defer(job) end end "
                      "task.defer(job)");
    const luna::ExecutionResult Result = S.Execute("return 1");
    Check(!Result.IsSuccess() &&
              Result.Message().find("resume limit") != std::string::npos &&
              S.Get<double>("count").ValueOr(100) <= 1.0,
          "synchronous limits count other scheduled tasks too");
  }

  {
    luna::State S;
    Check(S.Execute("function shared() "
                    "local t = {} "
                    "for i = 1, 12 do t = {a = t, b = t} end "
                    "return t end").IsSuccess(),
          "shared table conversion fixture runs");
    const luna::Outcome<luna::OwnedValue> Copied =
        S.Call<luna::OwnedValue>("shared");
    const luna::OwnedTable *Table =
        Copied ? Copied.Value().AsTable() : nullptr;
    Check(Table && Table->Fields.size() == 2 &&
              Table->Fields[0].Value.AsTable() ==
                  Table->Fields[1].Value.AsTable(),
          "shared subtables are copied once instead of exponentially");
  }

  {
    luna::StateOptions Options;
    Options.MaxConversionValues = 12;
    luna::State S(Options);
    Check(S.Execute("function many() local t = {} "
                    "for i = 1, 20 do t[i] = i end return t end")
              .IsSuccess() &&
              !S.Call<luna::OwnedValue>("many").IsSuccess(),
          "host-side value conversion respects its element limit");

    luna::StateOptions Bytes;
    Bytes.MaxConversionBytes = 256;
    luna::State Small(Bytes);
    Check(!Small.Set("tooBig",
                     luna::OwnedValue::Text(std::string(1024, 'x')))
                  .IsSuccess() &&
              Small.Execute("assert(2 + 2 == 4)").IsSuccess(),
          "host conversion rejects large strings without damaging the state");
  }

  {
    luna::OwnedValue Input = luna::OwnedValue::Table();
    Input.SetField("number", 1.5).SetField("nested",
        luna::OwnedValue::Table().SetField("key", "value"));
    const luna::Outcome<std::string> Packed = luna::Serialize(Input);
    std::uint32_t Seed = 0x1A2B3C4D;
    bool Returned = Packed.IsSuccess();
    for (int Attempt = 0; Attempt < 256 && Returned; ++Attempt) {
      std::string Bytes = Packed.Value();
      const int Changes = 1 + (Attempt % 3);
      for (int Index = 0; Index < Changes; ++Index) {
        Seed = Seed * 1664525u + 1013904223u;
        const std::size_t Offset = Seed % Bytes.size();
        Seed = Seed * 1664525u + 1013904223u;
        Bytes[Offset] = static_cast<char>(Seed & 0xFF);
      }
      try {
        (void)luna::Deserialize(Bytes);
      } catch (...) {
        Returned = false;
      }
    }
    Check(Returned, "mutated binary inputs return outcomes without exceptions");
  }
}

void TestStatePool() {
  // A limit can be enough to allocate a VM but not to open its libraries.
  for (std::size_t Bytes = 1024; Bytes <= 64 * 1024; Bytes += 1024) {
    luna::StateOptions Limited;
    Limited.MemoryLimitBytes = Bytes;
    Limited.IsolateGlobals = true;
    Limited.Sandbox = true;
    luna::State State(Limited);
    Check(!State.IsReady() || State.MemoryUsed() <= Bytes,
          "startup either succeeds within its limit or leaves no ready state");
  }

  std::map<std::string, std::string> Sources;
  Sources["config"] = "return { volume = 1 }";
  luna::StatePoolOptions Options;
  Options.Setup = [&Sources](luna::State &State) {
    State.Bindings().Register("add",
                              [](double A, double B) { return A + B; });
    (void)luna::RegisterTaskLibrary(State.Bindings());
    (void)State.SetModuleResolver(luna::MapResolver(Sources));
  };
  // Leases come back on several threads at once below, so this is atomic.
  std::atomic<int> Released{0};
  Options.OnRelease = [&Released](luna::State &) { ++Released; };
  Options.MaxIdle = 1;
  luna::StatePool Pool(Options);

  {
    luna::StatePool::Lease First = Pool.Acquire();
    Check(First && Pool.Created() == 1 && Pool.Leased() == 1,
          "a lease makes a state");
    Check(First->Execute("leftover = add(1, 2)\n"
                         "function helper() return 1 end\n"
                         "require('config').volume = 9\n"
                         "task.delay(100, function() end)")
              .IsSuccess(),
          "a leased state runs scripts");
    Check(First->Get<double>("leftover").ValueOr(0.0) == 3.0,
          "the host reads a lease's globals");
    Check(!First->Execute("string.extra = 1").IsSuccess(),
          "a pooled state's libraries are read-only");
    Check(!First->Bindings().Register("late", [] {}).IsSuccess() &&
              !First->SetModuleLoader(luna::DirectoryLoader(".")).IsSuccess(),
          "a pooled state's configuration is locked");
  }
  Check(Pool.Idle() == 1 && Pool.Leased() == 0 && Released == 1,
        "a lease returns its state");

  {
    luna::StatePool::Lease Again = Pool.Acquire();
    Check(Pool.Created() == 1, "a returned state is reused");
    Check(Again->Execute("assert(leftover == nil and helper == nil)\n"
                         "assert(require('config').volume == 1)\n"
                         "assert(add(2, 2) == 4)")
              .IsSuccess(),
          "a reused state shows nothing of the last lease");
    const luna::RuntimeStatistics Stats = Again->Statistics();
    Check(Stats.Tasks == 0 && Stats.Clock == 0.0,
          "a reused state has no tasks and a fresh clock");

    luna::StatePool::Lease Other = Pool.Acquire();
    Check(Pool.Created() == 2 && Pool.Leased() == 2,
          "a second lease at once makes a second state");
  }
  Check(Pool.Idle() == 1, "MaxIdle bounds the idle states");

  std::atomic<int> Done{0};
  std::vector<std::thread> Workers;
  for (int Worker = 0; Worker < 4; ++Worker)
    Workers.emplace_back([&Pool, &Done] {
      for (int Round = 0; Round < 25; ++Round) {
        luna::StatePool::Lease Lease = Pool.Acquire();
        if (Lease->Execute("x = (x or 0) + 1 assert(x == 1)").IsSuccess())
          ++Done;
      }
    });
  for (std::thread &Worker : Workers)
    Worker.join();
  Check(Done == 100, "leases work from several threads, each one clean");

  Pool.Prewarm(4);
  Check(Pool.Idle() == 1, "Prewarm respects MaxIdle");

  luna::StatePoolOptions Tiny;
  Tiny.Options.MemoryLimitBytes = 1;
  luna::StatePool Unready(Tiny);
  bool Refused = false;
  try {
    (void)Unready.Acquire();
  } catch (const std::exception &) {
    Refused = true;
  }
  Check(Refused && Unready.Idle() == 0 && Unready.Leased() == 0,
        "a state that could not start is never leased");

  luna::StatePool::Lease Holder;
  luna::StatePoolOptions Dropping;
  Dropping.Setup = [&Holder](luna::State &State) {
    State.Bindings().Register("drop", [&Holder] { Holder.Release(); });
  };
  luna::StatePool Small(Dropping);
  Holder = Small.Acquire();
  luna::State *Running = Holder.Get();
  Check(Running->Execute("drop() kept = 1").IsSuccess() && !Holder &&
            Small.Idle() == 0,
        "a lease returned from inside its own script is set aside");
  {
    luna::StatePool::Lease Next = Small.Acquire();
    Check(Small.Created() == 1 && Next.Get() == Running &&
              Next->Execute("assert(kept == nil)").IsSuccess(),
          "a state set aside is reset and reused once its script returned");
  }

  luna::StateOptions Isolated;
  Isolated.IsolateGlobals = true;
  luna::State Alone(Isolated);
  Alone.Bindings().Register("reset", [&Alone] { return Alone.Reset(); });
  Check(Alone.Execute("x = 5 assert(not reset())").IsSuccess() &&
            Alone.Get<double>("x").ValueOr(0.0) == 5.0,
        "a state cannot be reset from inside its own script");
  Check(Alone.Set("y", 2.0).IsSuccess() &&
            Alone.Execute("assert(y == 2)").IsSuccess(),
        "the host writes the globals scripts see");
  Check(Alone.Reset() && !Alone.Get<double>("x").IsSuccess() &&
            Alone.Execute("assert(x == nil and reset ~= nil)").IsSuccess(),
        "Reset drops script globals and keeps the bindings");
}

int main() {
  // Unbuffered, so the last line printed survives a crash.
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("luna tests\n");
  TestFunctions();
  TestSuspension();
  TestValues();
  TestNamespaces();
  TestClasses();
  TestAliases();
  TestExtension();
  TestOwnership();
  TestInterrupt();
  TestChunks();
  TestStateLifetime();
  TestReflection();
  TestValidation();
  TestIndexFallback();
  TestIteration();
  TestScheduler();
  TestSchedulerBookkeeping();
  TestEnumObjects();
  TestSuspendFromMetamethod();
  TestContainers();
  TestLimits();
  TestSignals();
  TestSignalChangesWhileFiring();
  TestOverloads();
  TestDiagnostics();
  TestDefinitions();
  TestBaseClasses();
  TestHandlerOutlivesTask();
  TestUnregisteredClassRefused();
  TestNestedSchedulerEntry();
  TestChunkYields();
  TestInterruptWithoutBudget();
  TestRegistrationNeverThrows();
  TestMapNumericKeys();
  TestOverloadsAreStrict();
  TestFinishedTasksAreReclaimed();
  TestTaskFailuresAreReported();
  TestReturnsReferencesAndMoves();
  TestFailedCommitLeavesNothing();
  TestNameBelongsToOneType();
  TestChunksAreReleased();
  TestBindingsAreLocked();
  TestSuspensionEdges();
  TestSignalWaitValues();
  TestStrictMembers();
  TestValuesRoundTrip();
  TestNumbersAtTheEdge();
  TestStateMovesAndGoes();
  TestSymbolsAreSafeToRead();
  TestDiagnosticsAndDefinitions();
  TestOutOfMemoryAtTaskCreation();
  TestTaskLibrary();
  TestWakeFromAnotherThread();
  TestChunkReturnedToScript();
  TestEnumeratorTypes();
  TestPublicClassTrait();
  TestScriptSignals();
  TestInspectingValues();
  TestHostAccess();
  TestDelegateReturns();
  TestDelegateThreadReuse();
  TestModules();
  TestDirectoryLoader();
  TestNamedChunks();
  TestSandboxOption();
  TestResultHelpers();
  TestBuilderConveniences();
  TestMethodCalls();
  TestTypedDefinitions();
  TestCallStatistics();
  TestRuntimeStatistics();
  TestProfiler();
  TestPromises();
  TestTaskHandles();
  TestModuleReload();
  TestDebugger();
  TestTaskBudgets();
  TestModuleResolvers();
  TestObjectHandles();
  TestSerialization();
  TestSchedulerLimits();
  TestSchedulerCorrections();
  TestRegistrationAndValueCorrections();
  TestSignalAndOwnershipCorrections();
  TestAuditRuntimeFixes();
  TestAuditDataFixes();
  TestFurtherHardening();
  TestStatePool();
  std::printf("\n%d checks, %d failure%s\n", Cases, Failures,
              Failures == 1 ? "" : "s");
  return Failures == 0 ? 0 : 1;
}
