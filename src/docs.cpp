#include <luna/state.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace luna {
namespace {
bool IsIdentifier(std::string_view Text) {
  if (Text.empty())
    return false;
  if (!(Text.front() == '_' || (Text.front() >= 'a' && Text.front() <= 'z') ||
        (Text.front() >= 'A' && Text.front() <= 'Z')))
    return false;
  for (const char Character : Text) {
    const bool Ok = Character == '_' ||
                    (Character >= 'a' && Character <= 'z') ||
                    (Character >= 'A' && Character <= 'Z') ||
                    (Character >= '0' && Character <= '9');
    if (!Ok)
      return false;
  }
  return true;
}

bool IsReserved(std::string_view Text) {
  static const char *const Words[] = {
      "and", "break",    "do",     "else", "elseif", "end",   "false",
      "for", "function", "if",     "in",   "local",  "nil",   "not",
      "or",  "repeat",   "return", "then", "true",   "until", "while"};
  for (const char *Word : Words) {
    if (Text == Word)
      return true;
  }
  return false;
}

// A name that is a keyword cannot stand bare in a table type.
std::string KeyOf(std::string_view Name) {
  if (IsReserved(Name))
    return "[\"" + std::string(Name) + "\"]";
  return std::string(Name);
}

bool IsCallable(SymbolKind Kind) {
  return Kind == SymbolKind::Function || Kind == SymbolKind::Method ||
         Kind == SymbolKind::StaticMethod || Kind == SymbolKind::Factory ||
         Kind == SymbolKind::Constructor || Kind == SymbolKind::OverloadSet;
}

bool IsInstanceMember(const Symbol &Entry) {
  switch (Entry.Kind()) {
  case SymbolKind::Method:
  case SymbolKind::Property:
  case SymbolKind::Field:
    return true;
  case SymbolKind::OverloadSet:
    return Entry.Type() && Entry.Type()->Method;
  default:
    return false;
  }
}

std::string UntypedSignature(const Symbol &Entry) {
  if (Entry.Kind() == SymbolKind::OverloadSet)
    return "(...any) -> any";

  std::string Signature = "(";
  if (Entry.Arity() < 0) {
    Signature += "...any";
  } else {
    for (int Index = 0; Index < Entry.Arity(); ++Index) {
      if (Index > 0)
        Signature += ", ";
      Signature += Index >= Entry.Required() ? "any?" : "any";
    }
  }
  Signature += ") -> any";
  return Signature;
}

std::string FunctionType(const SymbolType &Type, const std::string &Self) {
  std::string Text = "(";
  bool First = true;
  auto Separate = [&] {
    if (!First)
      Text += ", ";
    First = false;
  };
  if (!Self.empty()) {
    Separate();
    Text += "self: " + Self;
  }
  for (const std::string &Parameter : Type.Parameters) {
    Separate();
    Text += Parameter;
  }
  if (Type.Variadic) {
    Separate();
    Text += "...any";
  }
  Text += ") -> ";
  Text += Type.Returns.empty() ? "()" : Type.Returns;
  return Text;
}

std::string CallType(const Symbol &Entry, const std::string &Self) {
  const SymbolType *Type = Entry.Type();
  if (!Type)
    return UntypedSignature(Entry);
  if (Entry.Kind() == SymbolKind::OverloadSet) {
    if (Type->Overloads.empty())
      return UntypedSignature(Entry);
    if (Type->Overloads.size() == 1)
      return FunctionType(Type->Overloads.front(), Self);
    std::string Text;
    for (const SymbolType &Candidate : Type->Overloads) {
      if (!Text.empty())
        Text += " & ";
      Text += "(" + FunctionType(Candidate, Self) + ")";
    }
    return Text;
  }
  return FunctionType(*Type, Self);
}

std::string ValueType(const Symbol &Entry) {
  if (IsCallable(Entry.Kind()))
    return CallType(Entry, std::string());
  if (Entry.Kind() == SymbolKind::Class)
    return "{}";
  const SymbolType *Type = Entry.Type();
  return Type && !Type->Value.empty() ? Type->Value : "any";
}

struct Node {
  std::map<std::string, Node> Children;
  std::vector<const Symbol *> Members;
};

void Indent(std::string &Out, int Depth) {
  Out.append(static_cast<std::size_t>(Depth) * 4, ' ');
}

struct ClassShape {
  const Symbol *Entry = nullptr;
  std::string TypeName;
  std::string Base;
  std::map<std::string, const Symbol *> Members;
};

// Whether a shape declares anything: a class's instance members go to its
// extern type, so a class with no statics leaves an empty shape.
bool HasContent(const Node &Shape) {
  for (const Symbol *Entry : Shape.Members) {
    if (!IsInstanceMember(*Entry) && Entry->Kind() != SymbolKind::Class)
      return true;
  }
  for (const auto &Child : Shape.Children) {
    if (HasContent(Child.second))
      return true;
  }
  return false;
}

// A name is declared as a shape when it has members to show, or when nothing
// else is published under it; otherwise the value published there wins (a
// signal instance under its class's name).
bool IsShaped(const Node &Parent, const std::string &Name) {
  const auto Child = Parent.Children.find(Name);
  if (Child == Parent.Children.end())
    return false;
  if (HasContent(Child->second))
    return true;
  for (const Symbol *Entry : Parent.Members) {
    if (Entry->Name() == Name && Entry->Kind() != SymbolKind::Class &&
        !IsInstanceMember(*Entry))
      return false;
  }
  return true;
}

void AppendBody(const Node &Shape, int Depth, std::string &Out) {
  std::vector<const Symbol *> Members = Shape.Members;
  std::sort(
      Members.begin(), Members.end(),
      [](const Symbol *A, const Symbol *B) { return A->Name() < B->Name(); });

  for (const Symbol *Entry : Members) {
    // A name that also owns members is declared below as a shape instead.
    if (IsShaped(Shape, Entry->Name()) || IsInstanceMember(*Entry) ||
        Entry->Kind() == SymbolKind::Class)
      continue;
    Indent(Out, Depth);
    Out += KeyOf(Entry->Name());
    Out += ": ";
    Out += ValueType(*Entry);
    Out += ",\n";
  }

  for (const auto &Child : Shape.Children) {
    if (!IsShaped(Shape, Child.first))
      continue;
    Indent(Out, Depth);
    Out += KeyOf(Child.first);
    Out += ": {\n";
    AppendBody(Child.second, Depth + 1, Out);
    Indent(Out, Depth);
    Out += "},\n";
  }
}

void AppendDeclaration(const std::string &Name, const Node &Shape,
                       std::string &Out) {
  Out += "declare ";
  Out += Name;
  Out += ": {\n";
  AppendBody(Shape, 1, Out);
  Out += "}\n\n";
}

void AppendMethod(const ClassShape &Class, const Symbol &Entry,
                  std::string &Out) {
  const SymbolType *Type = Entry.Type();
  if (Entry.Kind() == SymbolKind::OverloadSet || IsReserved(Entry.Name()) ||
      !Type) {
    Out += "    " + KeyOf(Entry.Name()) + ": " + CallType(Entry, Class.TypeName) +
           "\n";
    return;
  }
  Out += "    function " + Entry.Name() + "(self";
  int Index = 0;
  for (const std::string &Parameter : Type->Parameters)
    Out += ", arg" + std::to_string(++Index) + ": " + Parameter;
  if (Type->Variadic)
    Out += ", ...: any";
  Out += "): ";
  Out += Type->Returns.empty() ? "()" : Type->Returns;
  Out += "\n";
}

void AppendClass(const ClassShape &Class,
                 const std::map<std::string, const ClassShape *> &ByType,
                 std::string &Out) {
  std::set<std::string> Inherited;
  for (auto Base = ByType.find(Class.Base); Base != ByType.end();
       Base = ByType.find(Base->second->Base)) {
    for (const auto &Member : Base->second->Members)
      Inherited.insert(Member.first);
    Inherited.insert("IsA");
    if (Base->second == &Class)
      break;
  }

  Out += "declare extern type " + Class.TypeName;
  if (!Class.Base.empty() && ByType.count(Class.Base) != 0)
    Out += " extends " + Class.Base;
  Out += " with\n";
  for (const auto &Member : Class.Members) {
    if (Inherited.count(Member.first) != 0)
      continue;
    const Symbol &Entry = *Member.second;
    if (Entry.Kind() == SymbolKind::Method ||
        Entry.Kind() == SymbolKind::OverloadSet) {
      AppendMethod(Class, Entry, Out);
      continue;
    }
    const SymbolType *Type = Entry.Type();
    const std::string Value = Type && !Type->Value.empty() ? Type->Value : "any";
    Out += "    ";
    if (Type && Type->ReadOnly && !IsReserved(Entry.Name()))
      Out += "read ";
    Out += KeyOf(Entry.Name()) + ": " + Value + "\n";
  }
  if (Inherited.count("IsA") == 0 && Class.Members.count("IsA") == 0)
    Out += "    function IsA(self, arg1: string): boolean\n";
  Out += "end\n\n";
}
} // namespace

std::string GenerateDefinitions(const ReflectionSnapshot &Snapshot) {
  if (!Snapshot.IsValid())
    return std::string();

  Node Root;
  std::map<std::string, ClassShape> Classes;
  bool EnumObjects = false;
  for (const Symbol &Entry : Snapshot.Symbols()) {
    const std::string &Qualified = Entry.QualifiedName();
    std::vector<std::string> Segments;
    for (std::size_t Start = 0;;) {
      const std::size_t Dot = Qualified.find('.', Start);
      Segments.push_back(Dot == std::string::npos
                             ? Qualified.substr(Start)
                             : Qualified.substr(Start, Dot - Start));
      if (Dot == std::string::npos)
        break;
      Start = Dot + 1;
    }

    bool Valid = !Segments.empty();
    for (const std::string &Segment : Segments)
      Valid = Valid && IsIdentifier(Segment);
    if (!Valid)
      continue;

    if (Entry.Type() && Entry.Type()->Value == "EnumItem")
      EnumObjects = true;

    if (Entry.Kind() == SymbolKind::Class) {
      ClassShape &Class = Classes[Qualified];
      Class.Entry = &Entry;
      const SymbolType *Type = Entry.Type();
      Class.TypeName =
          Type && !Type->TypeName.empty() ? Type->TypeName : Entry.Name();
      Class.Base = Type ? Type->Base : std::string();
    }

    Node *Cursor = &Root;
    for (std::size_t Index = 0; Index + 1 < Segments.size(); ++Index)
      Cursor = &Cursor->Children[Segments[Index]];
    Cursor->Members.push_back(&Entry);
  }

  for (const Symbol &Entry : Snapshot.Symbols()) {
    if (!IsInstanceMember(Entry))
      continue;
    const std::string &Qualified = Entry.QualifiedName();
    const std::size_t Dot = Qualified.rfind('.');
    if (Dot == std::string::npos)
      continue;
    const auto Owner = Classes.find(Qualified.substr(0, Dot));
    if (Owner != Classes.end() && IsIdentifier(Entry.Name()) )
      Owner->second.Members[Entry.Name()] = &Entry;
  }

  std::map<std::string, const ClassShape *> ByType;
  for (const auto &Class : Classes) {
    if (Class.second.Entry && IsIdentifier(Class.second.TypeName) &&
        !IsReserved(Class.second.TypeName))
      ByType.emplace(Class.second.TypeName, &Class.second);
  }

  std::string Out;
  if (EnumObjects && ByType.count("EnumItem") == 0)
    Out += "declare extern type EnumItem with\n"
           "    read Name: string\n"
           "    read Value: number\n"
           "    read EnumName: string\n"
           "end\n\n";

  // Bases first, so each `extends` names a type already declared.
  std::set<std::string> Written;
  std::vector<const ClassShape *> Order;
  for (const auto &Class : ByType) {
    std::vector<const ClassShape *> Chain;
    for (const ClassShape *Cursor = Class.second;
         Cursor && Written.count(Cursor->TypeName) == 0;) {
      Chain.push_back(Cursor);
      Written.insert(Cursor->TypeName);
      const auto Base = ByType.find(Cursor->Base);
      Cursor = Base == ByType.end() ? nullptr : Base->second;
    }
    Order.insert(Order.end(), Chain.rbegin(), Chain.rend());
  }
  for (const ClassShape *Class : Order)
    AppendClass(*Class, ByType, Out);

  for (const auto &Entry : Root.Children) {
    // `declare end` is not Luau, and a global with that name cannot be written.
    if (IsReserved(Entry.first) || !IsShaped(Root, Entry.first))
      continue;
    AppendDeclaration(Entry.first, Entry.second, Out);
  }

  std::vector<const Symbol *> Values = Root.Members;
  std::stable_sort(Values.begin(), Values.end(),
                   [](const Symbol *A, const Symbol *B) {
                     if (A->Name() != B->Name())
                       return A->Name() < B->Name();
                     // A class and the value published under its name: the
                     // value is what the global holds.
                     return A->Kind() != SymbolKind::Class &&
                            B->Kind() == SymbolKind::Class;
                   });
  const std::string *Previous = nullptr;
  for (const Symbol *Entry : Values) {
    // A name that also owns members is already declared as a shape.
    if (IsShaped(Root, Entry->Name()) || IsReserved(Entry->Name()) ||
        IsInstanceMember(*Entry))
      continue;
    if (Previous && *Previous == Entry->Name())
      continue;
    Previous = &Entry->Name();
    Out += "declare ";
    Out += Entry->Name();
    Out += ": ";
    Out += ValueType(*Entry);
    Out += "\n";
  }

  while (!Out.empty() && Out.back() == '\n')
    Out.pop_back();
  return Out;
}

std::string State::Definitions() const {
  return GenerateDefinitions(Reflection());
}

} // namespace luna
