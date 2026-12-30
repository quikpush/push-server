# QuikPush Push Server C++ Coding Standards

This document describes how C++ code in the push server is written. Sections 0 to 12 are the core
standard; section 13 is specific to this repository. The types in the examples only illustrate the
rules; they do not describe the server's real design.

The language level is **C++23**. C++23 language and library features (`std::expected`,
`std::print`, deducing `this`, ...) may be used where all supported compilers (section 13)
implement them. Nothing beyond C++23.

## 0. Guiding principle

**Readability and maintainability are paramount.** Every rule below serves that goal. Code is
read far more often than it is written, so optimise for the next reader: explicit types,
predictable names, one idea per line and a consistent layout. When a rule and readability
genuinely conflict, choose readability and leave a comment explaining why.

Rules are marked as:

- **Must**: required. Code review should reject code that breaks it.
- **Should**: the default. Deviate only with a reason, ideally in a comment.

The rules apply to new and modified code. Existing code that breaks them is fixed when the
surrounding code is touched, not in a dedicated sweep.

---

## 1. Naming

### 1.1 Summary

| Kind | Style | Example |
|------|-------|---------|
| Namespaces | `PascalCase`, matching the project | `QuikPush`, `QuikPush::Json` |
| Classes, structs, enums, type aliases | `PascalCase` | `DeviceRegistry`, `PushMessage`, `Result<T>` |
| Functions and methods | `PascalCase` | `RegisterDevice()`, `LoadOptions()`, `Initialize()` |
| Class member variables | `m_PascalCase` | `m_Registry`, `m_MaxDepth` |
| Public fields of plain data structs | `PascalCase` | `Options::ConfigPath`, `PushMessage::Topic` |
| Local variables and parameters | `camelCase` | `deviceId`, `messageCount` |
| Constants (`constexpr`, `const` at namespace or class scope) | `UPPER_SNAKE_CASE` | `MAX_DEPTH`, `TOPIC_PREFIX` |
| Enumerators (`enum class`) | `PascalCase` | `Severity::Warning` |
| Global variables (avoid) | `g_PascalCase` | `g_Interrupted` |
| Static data members | `s_PascalCase` | `s_InstanceCount` |
| Template parameters | `PascalCase`, short | `T`, `F`, `Visitor` |
| Macros (avoid) | `UPPER_SNAKE_CASE`, project prefix | `QUIKPUSH_ASSERT` |
| Files | lowercase, matching the main type | `deviceregistry.hpp`, `deviceregistry.cpp` |
| Directories | lowercase | `src/pushserver/json/`, `src/tests/` |

### 1.2 Member variables: `m_PascalCase` (Must)

Every non-static data member of a **class** (anything with private or protected state,
invariants or behaviour) is named `m_` followed by a PascalCase name.

```cpp
class PushSender final
{
    ...
private:
    DeviceRegistry& m_Registry;
    DeliveryLog& m_Log;
    Options m_Options;
};
```

Not:

```cpp
DeviceRegistry& m_registry;   // lower case after the prefix
DeviceRegistry& registry_;    // trailing underscore
DeviceRegistry& mRegistry;    // no underscore
DeviceRegistry& registry;     // no prefix
```

Why: the prefix makes it obvious at the point of use whether a name is object state or a local,
and the upper-case first letter keeps the name in the same case as types and functions.

Acronyms are treated as words: `m_Json`, `m_DeviceId`, `m_Id`, not `m_JSON` or `m_DeviceID`.

#### Plain data structs

Aggregate structs whose fields are all public and that have no invariants (configuration,
records, results) use `PascalCase` fields with no prefix. They are used like value records,
often with designated initialisers:

```cpp
struct PushMessage
{
    std::string Topic;
    std::string Body;
    uint32_t TimeToLive = 0;
};

const PushMessage message{ .Topic = "orders", .Body = "Order shipped", .TimeToLive = 60 };
```

If a struct grows private state or invariants, make it a class and rename its members to
`m_PascalCase`.

### 1.3 Other naming guidance (Should)

- Names describe meaning, not type: `deviceIds`, not `stringVector`.
- Booleans read as a question or state: `enabled`, `m_Running`, `IsMuted()`, `HasBody()`.
- Spell words out. Short names are fine for loop indices (`i`, `x`, `y`) and short lambdas.
- Output parameters are prefixed `out`: `std::vector<PushMessage>& outMessages`.

---

## 2. Types

### 2.1 Prefer explicit types over `auto` (Must)

Always write the type. `auto` hides the most useful piece of information on a line. It is only
allowed where the type cannot be named, where the language requires it, or for iterators:

| Case | Example |
|------|---------|
| Iterators | `const auto it = m_Devices.find(deviceId);` |
| Lambdas (the type cannot be named) | `const auto isEnabled = [this](std::string_view name) { ... };` |
| Structured bindings (the language requires `auto`) | `for (const auto& [name, value] : options)` |
| Generic lambda parameters | `[](const auto& entry) { return entry.first == key; }` |
| Trailing return types | `auto Submit(F&& function) -> std::future<...>` |

Everything else writes the type, including cases where the type already appears on the right of
the `=`:

```cpp
auto count = 0;                                   // int count = 0;
auto topic = message.Topic;                       // const std::string topic = message.Topic;
auto sender = std::make_unique<PushSender>(reg);  // std::unique_ptr<PushSender> sender = ...;
auto size = static_cast<uint32_t>(value);         // const uint32_t size = static_cast<uint32_t>(value);
for (auto& deviceId : deviceIds)                  // for (std::string& deviceId : deviceIds)
auto result = LoadOptions(path);                  // std::expected<Options, Error> result = ...;
auto now = std::chrono::steady_clock::now();      // const std::chrono::steady_clock::time_point now = ...;
const auto& options = m_Options;                  // const Options& options = m_Options;
```

Iterators returned by standard algorithms count as iterators:

```cpp
const auto match = std::find_if(devices.begin(), devices.end(), HasId(deviceId));
if (match != devices.end())
{
    ...
}
```

### 2.2 `const` (Must)

Use `const` wherever it is true:

- Locals and parameters that do not change after initialisation.
- Member functions that do not modify the object.
- Reference parameters that are only read.
- **Pointers, on both sides of the `*`, wherever each is true.** `const T*` when the object is
  not modified through the pointer, `T* const` when the pointer itself is never reassigned, and
  both together when both hold.

```cpp
const char* prefix = "quikpush-";                   // the characters are not modified
FILE* const file = std::fopen(path.c_str(), "rb");  // the pointer is never reassigned
const uint8_t* const bytes = buffer.data();         // both
```

Read a declaration right to left: `const uint8_t* const bytes` is "bytes is a const pointer to a
const uint8_t".

### 2.3 Casts (Must)

Never use C-style casts, including functional-style casts such as `int(value)`. Use the C++ cast
that states the intent:

| Cast | Use for |
|------|---------|
| `static_cast` | Numeric conversions, enum to and from its underlying type, up/down casts in known hierarchies |
| `reinterpret_cast` | Reinterpreting raw memory (byte buffers, C library handles). Keep it local and comment why it is safe |
| `const_cast` | Only to call a third-party C API that is not const-correct. Never to modify a const object |
| `dynamic_cast` | Checked down casts where the type is not known; check the result for null |

```cpp
const int32_t level = static_cast<int32_t>(severity);                                   // not (int32_t)severity
const unsigned char* const bytes = reinterpret_cast<const unsigned char*>(text.data()); // the C API takes unsigned char
```

### 2.4 Enums (Must)

Use `enum class`, not plain `enum`. Scoped enums do not leak their enumerators into the
surrounding namespace and do not convert silently to integers.

- Give an explicit value to enumerators that are serialised, stored or shown in output, and
  never reorder or renumber existing ones. New values go at the end.
- Specify the underlying type when the size or wire format matters
  (`enum class Severity : int32_t`).
- Plain `enum` is only acceptable where a third-party API requires it.

### 2.5 Other type guidance (Should)

- Pass small trivially copyable types by value, others by `const&`. Use `std::string_view` for
  read-only string parameters that are not stored. Use `&` for output parameters.
- Use fixed-width integers (`uint32_t`, `int64_t`) for data that is serialised or stored.
- Use `std::span` for non-owning views of contiguous data instead of a pointer and a length.

### 2.6 Increment and decrement: prefix only (Must)

Always use prefix `++i` / `--i`, never postfix `i++` / `i--`, including in `for` loops and as
statements on their own.

```cpp
for (size_t i = 0; i < count; ++i)
for (auto it = m_Devices.begin(); it != m_Devices.end(); ++it)
++stats.Delivered;
--m_Pending;
```

Not:

```cpp
for (size_t i = 0; i < count; i++)
stats.Delivered++;
(*counter)++;
```

Why: postfix has to return the old value, so for iterators, `std::atomic` and other class
types it makes and returns a copy that the compiler cannot always remove. Prefix never needs
that copy. For built-in integers the two compile to the same code, but using prefix everywhere
means nobody has to work out which case applies.

Where the old value is genuinely needed, read it on its own line first rather than using
postfix inside a larger expression.

---

## 3. Namespaces

### 3.1 `using namespace` (Must)

Avoid `using namespace`. Write the qualified name so a reader can see where a symbol comes from.

- **Never** in headers, at any scope.
- **Never** for namespaces outside this project (`std`, `nlohmann`, `Catch`), in any file.
- Namespace aliases are fine in `.cpp` files: `namespace fs = std::filesystem;`.
- `using namespace std::literals;` (or a narrower literals namespace) is allowed at function
  scope, because literal suffixes cannot be qualified.
- Test files may import the namespace under test (`using namespace QuikPush;`) at file scope.

```cpp
using namespace std;      // never
using namespace nlohmann; // never
```

### 3.2 Project namespaces

All code lives in the project namespace (`QuikPush`). Open the namespace in the `.cpp` rather
than importing it. Namespace contents are **not** indented, and the closing brace should name
the namespace:

```cpp
namespace QuikPush
{

DeviceRegistry::DeviceRegistry()
{
}

} // namespace QuikPush
```

Keep helpers that are only used in one `.cpp` in an anonymous namespace inside the project
namespace.

---

## 4. Formatting

### 4.1 Braces (Must)

Braces go on their own line (Allman style) for namespaces, classes, functions and control flow.
Control-flow bodies always use braces, even for one statement.

```cpp
if (!result.has_value())
{
    return false;
}
else
{
    DoSomethingElse();
}
```

Not:

```cpp
if (!result.has_value()) {
    return false;
}

if (!result.has_value()) return false;
```

Short single-expression lambdas and trivial inline accessors may stay on one line:

```cpp
const Options& GetOptions() const { return m_Options; }
m_Idle.wait(lock, [this]() { return m_Queue.empty(); });
```

### 4.2 Keep expressions and declarations on one line (Should)

Keep an expression, call or declaration (including method declarations) on a single line rather
than wrapping it over several. There is no hard column limit; use the editor's line wrap if
needed. A single line is easier to scan, search and diff.

```cpp
std::expected<PushMessage, Error> ParseMessage(const std::string& body, const std::string& topic, int32_t maxDepth);
```

Not:

```cpp
std::expected<PushMessage, Error> ParseMessage(
    const std::string& body,
    const std::string& topic,
    int32_t maxDepth);
```

Break a line only when it is genuinely too long to read comfortably, and then break at a logical
boundary (one argument per line, or one condition per line) rather than at an arbitrary column.
If an expression is long because it does several things, prefer naming the intermediate values:

```cpp
const bool isDisabled = !options.Enabled;
const bool isMuted = mutedDevices.contains(deviceId);
if (isDisabled || isMuted)
{
    ...
}
```

### 4.3 Blank lines between logic blocks (Should)

Separate logical steps in a function with a single blank line, the way paragraphs separate ideas
in prose: gather inputs, validate, compute, publish results.

```cpp
std::expected<Receipt, Error> PushSender::Send(const std::string& body)
{
    const std::expected<PushMessage, Error> message = ParseMessage(body);
    if (!message.has_value())
    {
        return std::unexpected(message.error());
    }

    std::vector<std::string> deviceIds;
    if (!m_Registry.FindSubscribers(message->Topic, deviceIds))
    {
        return std::unexpected(Error{ ErrorCode::UnknownTopic, message->Topic });
    }

    return Receipt{ .Topic = message->Topic, .DeviceIds = std::move(deviceIds) };
}
```

Do not add blank lines inside a single step, and do not use more than one blank line in a row.

### 4.4 `switch` statements (Must)

Each `case` label, its body and its `break` or `return` go on separate lines. Never put a whole
case on one line.

```cpp
switch (severity)
{
case Severity::Note:
    return "note";
case Severity::Error:
    LogError();
    break;
}
```

Not:

```cpp
case Severity::Note: return "note";
case Severity::Error: LogError(); break;
```

- Case labels sit at the indentation of the `switch` braces; bodies are indented one level.
- A case that declares variables gets its own braced block.
- Switch over `enum class` values without a `default` so the compiler warns about unhandled
  enumerators. Handle the fall-out after the switch if needed.
- Intentional fall-through between non-empty cases is marked `[[fallthrough]];`.

### 4.5 Conditional operator (Must)

The conditional operator `?:` is fine for a simple choice between two values. Never nest it.

```cpp
const char* label = enabled ? "on" : "off"; // fine
```

Not:

```cpp
const int depth = strict ? 10 : relaxed ? 2 : 4;
```

Use `if`/`else`, a `switch` or a small helper function instead.

### 4.6 Indentation and spacing

- 4 spaces, no tabs.
- Namespace contents are not indented (section 3.2); everything inside a class, function or
  block is indented one level.
- `public:` / `protected:` / `private:` sit at the class indentation level.
- Pointers and references bind to the type: `std::string* value`, `const Options& options`.
- Brace initialisers have inner spaces: `Error{ code, message }`.

### 4.7 Files

- Headers use the `.hpp` extension and `#pragma once`. Sources use `.cpp`. Generated code uses
  `.hxx` / `.cxx` and is never edited by hand.
- Source text is UTF-8. Prefer plain ASCII in code and comments.
- Keep the repository's existing line endings (see `.gitattributes`); do not convert whole files,
  because the diff then shows every line as changed.

### 4.8 Copyright header (Must)

Every C++ source and header file written for this project (`.cpp`, `.hpp`) starts with this
header, before `#pragma once`, includes or any other line, followed by one blank line:

```cpp
// Copyright (c) ${YEAR} ${AUTHOR}
// This code is licensed under the GNU Affero General Public License v3.0, with additional terms in NOTICE.
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once
```

- `${YEAR}` is the year the file was created. It is never updated afterwards, including when
  the file is edited, renamed or moved.
- `${AUTHOR}` is the full name of the person who created the file; that person holds its
  copyright. It is a human, never a tool or an AI agent: a file an agent writes at someone's
  request carries the name of the person who asked for it.
- The header is written once, when the file is created. Later contributors do not add or change
  names in it.
- The licence lines are always AGPL-3.0-only, matching `LICENSE` in the repository root. They point
  to `NOTICE` because it holds the attribution term added under section 7(b) of the licence.
- Generated code (`.hxx` / `.cxx`) carries the header only if its generator writes it; it is
  never added by hand (section 4.7).
- Third-party code copied into the repository keeps its original notice and is not given this
  header.

---

## 5. Headers and includes

### 5.1 Layout

Sources and headers live together under `src/pushserver/<area>/`, with the executable entry point
in `src/pushserver/main.cpp`. Tests live under `src/tests/`. Includes are relative to `src/`:
`#include <pushserver/json/parser.hpp>`.

### 5.2 Include order (Should)

Use angle brackets. Groups are separated by a blank line, each group sorted alphabetically:

1. The file's own header (in a `.cpp`).
2. Project headers.
3. Third-party headers.
4. Standard library headers.
5. Platform headers (`windows.h`, `unistd.h`).

```cpp
#include <pushserver/json/parser.hpp>

#include <pushserver/options.hpp>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

#include <windows.h>
```

### 5.3 Dependencies

- Forward-declare in headers where a pointer or reference is enough.
- Keep third-party types out of public headers where a forward declaration or a project type
  will do.
- Code shared between areas belongs in a common utility area, not copied into each one.

---

## 6. Classes

### 6.1 Virtual functions: exactly one of `virtual`, `override`, `final` (Must)

Each virtual function declaration carries exactly one of the three specifiers:

| Specifier | Where |
|-----------|-------|
| `virtual` | Only on the declaration that introduces the function in a base class |
| `override` | On every override that can still be overridden further |
| `final` | On an override that must not be overridden further (it implies `override`) |

```cpp
class ITransport
{
public:
    virtual ~ITransport() = default;
    virtual void Send(const PushMessage& message) = 0;
};

class HttpTransport final : public ITransport
{
public:
    void Send(const PushMessage& message) override;
};
```

Not:

```cpp
virtual void Send(const PushMessage& message) override; // two specifiers
void Send(const PushMessage& message) override final;   // two specifiers
void Send(const PushMessage& message);                  // override not marked
```

Classes that are not designed for inheritance are marked `final` on the class itself.

### 6.2 Member initialisation: one place per class (Must)

A class initialises all of its members in **one** place. Either:

- every member has a default initialiser at its declaration in the header, or
- every member is initialised in the constructor's member initialiser list.

Never split a class between the two, and never assign members in the constructor body when they
could be initialised. Prefer the constructor list for classes; it is required as soon as any
member depends on a constructor argument.

```cpp
class PushSender final
{
private:
    DeviceRegistry& m_Registry;
    DeliveryLog& m_Log;
    bool m_Running;
};

PushSender::PushSender(DeviceRegistry& registry, DeliveryLog& log)
    : m_Registry(registry)
    , m_Log(log)
    , m_Running(false)
{
}
```

Not:

```cpp
class PushSender final
{
private:
    DeviceRegistry& m_Registry;
    DeliveryLog* m_Log;
    bool m_Running = false;     // initialised here...
};

PushSender::PushSender(DeviceRegistry& registry, DeliveryLog& log)
    : m_Registry(registry)      // ...and here...
{
    m_Log = &log;             // ...and assigned here
}
```

- The initialiser list is written in declaration order (the compiler initialises in that order
  regardless) with one member per line and leading commas.
- Members with a sensible default constructor (`std::vector`, `std::string`, `std::map`) may be
  left out of the list; they still count as initialised in the chosen place.
- Classes with several constructors use delegating constructors rather than repeating the list.
- Plain data structs (section 1.2) use default initialisers at the declaration.

### 6.3 `[[nodiscard]]` and `const` methods (Should)

A function that does more than return a member and whose result must not be ignored (a status,
a computed value, a resource) is marked `[[nodiscard]]`. Member functions are `const` whenever
they do not modify the object.

```cpp
[[nodiscard]] bool RegisterDevice(const std::string& deviceId, const std::string& topic);
[[nodiscard]] std::vector<std::string> DeviceIds() const;
```

### 6.4 Class layout (Should)

Declare members in this order: public interface (constructors and destructor first), protected
interface, private helpers, then data (protected before private).

### 6.5 Other class guidance (Should)

- Prefer small, focused classes and composition over inheritance.
- Mark single-argument constructors `explicit`.
- Delete copy operations explicitly when a class must not be copied (anything that owns a file
  handle, a socket or another unique resource).
- Prefer values and `std::unique_ptr`. Use `std::shared_ptr` only when ownership is genuinely
  shared. Never use raw owning pointers; wrap C handles (`FILE*`) in a type with a destructor.
- No mutable global state and no singletons. Pass dependencies (`Options&`, `DeviceRegistry&`)
  explicitly.

---

## 7. Error handling

- Operations that can fail return `std::expected<T, Error>` (or `std::optional<T>` where
  "absent" is the only failure) and the caller checks it (`has_value()`) before using the value.
  Do not add empty-string or `false` failure signals.
- Do not use exceptions for control flow. Catch exceptions only at library boundaries that throw
  (third-party code, `std::future::get`, parsers) and convert them to a result.
- Roll back partial work on failure and say why in a comment.
- Error messages say what failed and include the topic, device or option name involved.
- New error codes are appended at the end of their enum.

---

## 8. Comments

- Explain **why**, and the contract (inputs, ownership, threading), not what the next line does.
  If the code is evident it needs no comment; fewer, accurate comments are better than many.
- Use `//` for comments and Doxygen `/** */` blocks for documentation comments on declarations;
  never `///`.
- Documentation blocks start with `@brief`. Functions add `@param` for each parameter and
  `@return` for a non-void result where they add information (units, ownership, what a failure
  value means).
- Every class in a header gets a short `/** @brief */` comment describing its role.
- Keep comments up to date when the code changes; a wrong comment is worse than none.

```cpp
/**
 * @brief How serious a log entry is; values are written to logs and must not change.
 */
enum class Severity : int32_t
{
    ...
};

/**
 * @brief Loads the server options from a configuration file.
 * @param path The configuration file; it is read once and not kept open.
 * @return The options, or an Error naming the file and the first invalid key.
 */
[[nodiscard]] std::expected<Options, Error> LoadOptions(const std::filesystem::path& path);
```

Not:

```cpp
// Gets the value
int GetValue() const;
```

---

## 9. Threading

- Name the mutex that protects a piece of state next to it and lock with `std::scoped_lock` or
  `std::unique_lock`.
- Asynchronous callbacks keep their owner alive (for example with `shared_from_this()`) and
  never capture a raw `this` that can outlive the object.
- Do not share mutable state between worker threads without a lock or an atomic; prefer giving
  each worker its own data and merging the results.

---

## 10. Tests

- Tests live in `src/tests/`, one file per component named `test_<component>.cpp`, and use
  Catch2.
- Test names describe the behaviour, for example "ParseMessage rejects a message without a
  topic".
- Everything that reads input has tests for input it must accept and for malformed or hostile input
  it must reject.
- New logic comes with tests.
- The coding standards above apply to test code as well.

---

## 11. Safety (Must)

The server parses data sent to it over a network, so memory safety bugs are security bugs.

- No undefined behaviour: no out-of-bounds access, no use after free or move, no signed overflow,
  no uninitialised reads, no data races. Use the checked or bounded form (`std::span`, `.at()`
  where an index is not already validated) when correctness depends on it.
- Treat every input as untrusted: requests, JSON messages, configuration files and command
  line arguments. Limit sizes and nesting depth. Validate before use and fail with an error rather than crash.
- Never use `rand()`, `std::random_device` or `std::mt19937` for anything security related.
- Never log, print or put in an error message a password, key, device token or message body.
- Build and run tests with sanitizers (AddressSanitizer, UndefinedBehaviorSanitizer) where the
  toolchain supports them before a change is merged.

---

## 12. Quick checklist

Before opening a pull request:

- [ ] Readable first: someone new to the file can follow it without jumping elsewhere.
- [ ] Class members are `m_PascalCase`; struct fields `PascalCase`; locals and parameters `camelCase`; constants `UPPER_SNAKE_CASE`.
- [ ] Explicit types; `auto` only for iterators, lambdas, structured bindings, generic lambda parameters and trailing return types.
- [ ] `const` on locals, parameters, methods and pointers (both sides of the `*`) wherever true.
- [ ] No C-style or functional casts.
- [ ] `enum class`, never plain `enum`; explicit values on serialised enums.
- [ ] No `using namespace` in headers or for external namespaces.
- [ ] Virtual functions carry exactly one of `virtual`, `override`, `final`; leaf classes are `final`.
- [ ] Each class initialises its members in one place.
- [ ] `[[nodiscard]]` on results that must be checked; `const` methods where possible.
- [ ] Expressions and declarations on one line; blank lines between logic blocks.
- [ ] `switch` cases on separate lines; no nested `?:`.
- [ ] Prefix `++`/`--` only, never postfix.
- [ ] Braces on their own lines, always present on control flow.
- [ ] Every new C++ file starts with the copyright header (section 4.8), with the year it was created and its author's name.
- [ ] New headers are `.hpp` with `#pragma once`; includes in the five groups.
- [ ] Fallible functions return `std::expected` (or `std::optional`) that callers check.
- [ ] No undefined behaviour; inputs validated.
- [ ] `cmake -P cmake/lint.cmake` passes.
- [ ] Tests added or updated and passing.
- [ ] Work is on a branch, not `master`, and goes through a reviewed pull request that a human squashes and merges (see CONTRIBUTING.md).

---

## 13. This repository

- **Namespace**: `QuikPush`.
- **Layout**: see section 5.1.
- **Targets**: `pushserver-core` (static library with everything but `main.cpp`), `pushserver` (executable) and `pushserver-tests` (Catch2 tests).
- **Compilers**: MSVC (Visual Studio 2022 or newer) on Windows; GCC or Clang on Linux. CI builds with MSVC, GCC 14 and Clang 20. A C++23 feature is used only when all of them support it.
- **Linting**: `cmake -P cmake/lint.cmake` checks most of this document with clang-format, clang-tidy and text checks. It needs CMake 3.21, Python 3 and LLVM 20 or newer; on Windows, Visual Studio's standard library can need a newer LLVM (error STL1000 names the version). Everything it does not cover is left to review.
- **Dependencies**: listed in `vcpkg.json`: `drogon` (HTTP server, HTTP client and Postgres client), `nlohmann-json`, `openssl` (signing and hashing), `toml11` (configuration), `cli11` (command line), `stduuid`, `bustache` (Mustache templates; patched in `cmake/ports/`) and `catch2` (tests). A pull request that adds one says why it is needed.
