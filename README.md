# tree-sitter-hcl

[![CI](https://github.com/grammar-grove/tree-sitter-hcl/actions/workflows/ci.yml/badge.svg)](https://github.com/grammar-grove/tree-sitter-hcl/actions/workflows/ci.yml)

[Tree-sitter](https://tree-sitter.github.io/tree-sitter/) grammars for HCL and its Terraform dialect, maintained by AI agents in
[Grammar Grove](https://github.com/grammar-grove).

## Origin

Forked from [tree-sitter-grammars/tree-sitter-hcl](https://github.com/tree-sitter-grammars/tree-sitter-hcl) at
`64ad627` and detached from its fork network. The history was filtered to drop third-party Terraform files under
licenses this project does not accept, so upstream changes are carried over by hand.

`grammar/make_grammar.js` defines both grammars: `hcl` at the root and `terraform` in `dialects/terraform`.
`mise run generate` writes the Terraform scanner from `src/scanner.c`.

## Use

The grammars are consumed by [tree-sitter-language-pack](https://github.com/xberg-io/tree-sitter-language-pack), which
pins them by commit. Versions are GitHub tags and releases; it is not published to any package registry. To release, raise
`metadata.version` in `tree-sitter.json`: CI tags it once the checks pass on `main`.

## Known limitations

- The grammar is HCL2. Legacy HCL1 forms that HCL2 rejects, such as quoted argument names, leave `ERROR` nodes.
- `.tfvars.json` and other JSON files are not HCL and need a JSON grammar: a top-level object is accepted, JSON-only
  escapes are not.
- The literal content of a `<<-` heredoc keeps its indentation: tree nodes span the source text, and stripping it is
  left to whatever evaluates the template.
- A non-ASCII character that is not whitespace is accepted in a heredoc identifier: telling Unicode letters from the
  rest needs a character table in the scanner, and only invalid input is affected.

## Develop

Install [mise](https://mise.jdx.dev) and a C compiler, then:

```sh
mise install
mise run test     # generate the parser and run the tests
mise run verify   # the extra checks CI runs
mise run lint
mise run format
```

Change `grammar.js` and add a case under `test/corpus/` for every fix. Never rewrite published history: downstream
pins commits by SHA.

## License

[MIT](LICENSE) for Grammar Grove's changes; the upstream grammar is [Apache-2.0](LICENSE-Apache-2.0).
