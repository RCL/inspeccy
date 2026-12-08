# Inspeccy development

## Release versions

- When making changes, assess their release impact and propose an appropriate
  version bump, with a short reason, in the completion summary. Use a patch
  bump for compatible fixes, a minor bump for compatible new functionality,
  and a major bump for breaking public interfaces. For documentation or test
  changes alone, explain when no release bump is needed.
- Apply a bump when the user requests or approves it. Continue implementation
  without stopping to ask about the version. If the changes are covered by an
  already agreed unreleased version, say so instead of proposing another bump.
- `VERSION` is the source of the release number. When bumping it, also update
  `plugins/inspeccy-skills/.codex-plugin/plugin.json`,
  `plugins/inspeccy-skills/.claude-plugin/plugin.json`, and `CHANGELOG`.
  Keep past release entries intact. CMake generates the application version
  header; do not edit generated copies or add release numbers to README titles.
- File-format and protocol versions are independent of the release number.
  Change them only when their respective formats or contracts require it.
- Rebuild the affected applications and run
  `python tests/python/test_version_single_source.py`, setting `INSPECCY` to
  the rebuilt CLI executable if it is outside the standard build directories.
