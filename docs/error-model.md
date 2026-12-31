# Error model

For people who embed the libraries or work on them. The categories, the
rule for errors and warnings, and the format of the tools are in
[language.md §14 and §15.4](spec/language.md#14-diagnostics); the common
messages, with what to do, in
[Writing CADML §5](writing-cadml.md#5-what-the-common-messages-mean) and
[Upgrading §4](upgrading-to-0.4.md#4-the-warnings-and-what-to-do-about-each).

## 1. Types

| Stage | Diagnostic | Printed as |
|---|---|---|
| Parser | `ParseError` | `parse`, `schema`, `vocabulary`, `validation` |
| Compiler | `CompileError`; it passes on what the parser found | those, and `import`, `composition`, `lua`, `internal` |
| Evaluator | `FlatEvalError`, without categories | `engine` |
| Exporters | throw `std::runtime_error` | |

Each diagnostic has a message and a `SourceRange`. Each result has
`errors` and `warnings`, and `ok()` when there are no errors. A result
that is not ok must not be given to the next stage. The parser still
returns what it could read, for editors.

Nothing is logged: a warning is seen only when the caller shows
`warnings`.

## 2. Error or warning

A finding is an error when the solid would not be the one the file
describes, and a warning when the file builds what it says and probably
means something else.

What 0.4 made an error is a warning in a file that declares an older
version. The compiler and the parser choose by the version of the file
the text is in. In the engine every warning becomes an error from 0.4,
except those marked `advisory`.

The compiler and the engine each list at most 200 different errors and
200 warnings, then a count of the rest. Going over a limit, or a cancel,
ends an evaluation with one error and no parts.

## 3. Positions

A diagnostic points at a line the author can open. A pass that makes a
node copies the `SourceRange` of the element that caused it; it never
leaves it empty or invents one. `source_files` in the document turns the
file id into a path, also for a document read from a `.fcadml`.

A `.fcadml` holds the hash of each source. When a file on disk has
another hash, its positions are out of date: compile again before opening
an editor at one.

## 4. Text from files

A message may quote what a file or a script said. Quotes are cut to 120
characters, and the parser and the Lua runtime escape control characters
in them. A program that prints other text taken from a file, such as a
part's name, should pass it through `cadml::printable()` from
`<cadml/text.hpp>`.
