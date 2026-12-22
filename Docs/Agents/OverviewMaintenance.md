# Maintaining `gdtk-overview.md`

Read before finishing a change that may affect the overview. The rule itself is in `AGENTS.md`
("Documentation Maintenance"); this guide says what counts and how to apply it.

### When to update

Update `gdtk-overview.md` after a change that affects any of:

- **Project layout / solution structure** -- new folder, new vcxproj, file moved
  out of its old module, project renamed, new template added.
- **Build / dependency pipeline** -- new vendored dep, dep swapped, build script
  behavior change (e.g. `BuildScripts/build_dependencies.py` flow, output
  naming, generator flags), toolchain version bump, new compile define that
  changes the public surface (`-DTK_GL_ES_3_0` etc.).
- **Core engine architecture** -- new manager on the `Main` singleton, new
  subsystem, new render path, new pass, new UBO slot, new RHI backend, new
  resource type, new scene/ECS concept, new threading primitive.
- **Editor / tool surface** -- new editor window, new command, new plugin type,
  new project template, new import format, new packer mode.
- **Public API breakage or rename** -- class/function/file renamed or removed,
  serialization format version bump, behavior contract change for an existing
  API.
- **Section 14 (Quick File Lookup) drift** -- a header listed there moved or no
  longer exists, or a new key header is missing from the table.
- **Section 13 / Section 1 paths or facts** -- repo path, solution path, license,
  supported platforms / publish targets, primary build environment.

### When NOT to update

Skip the update for purely local changes that don't affect any of the above:
typo fixes, internal refactors with no API change, bug fixes that don't touch
the public surface, formatting / `.clang-format` tweaks, comments-only edits,
single-file optimizations.

### How to update

1. Read the current `gdtk-overview.md` and locate the section(s) affected
   (Section 2 layout, Section 3 engine core, Section 4 rendering, Section 14
   file lookup, etc.).
2. Apply the minimal edit -- adjust the existing prose or table row, do not
   duplicate content into a new section if it belongs in an existing one.
3. If a new area is introduced that no current section covers, add a new
   subsection in the right place and link it from Section 14 if a key file
   is involved.
4. Keep the tone and structure consistent with the rest of the file (no
   marketing language, no speculation, no "TODO" placeholders that aren't
   actually TODO'd in the code).
5. If the change also touches a section in `AGENTS.md` (this file), update
   both in the same commit.
6. Mention the overview update in the commit message, e.g.
   `docs(overview): ...` or `chore(overview): sync after <change>`.

### Examples of "meaningful change" vs "not"

- Meaningful: assimp output name flattened from `assimp-vc143-mt.lib` to
  `assimp.lib` (build pipeline change, downstream link line affected).
  -> Update Section 12 (Build & Run) and Section 14 if a new wrapper file
  becomes notable.
- Not meaningful: a one-line typo fix in a comment, a 5% faster inner loop
  in a pass, fixing a use-after-free in `Mesh::Init`.

### Staleness check

At the start of a session, if the agent spots that `gdtk-overview.md` no
longer matches the codebase (e.g. a listed file no longer exists, a manager
on `Main` is missing, a referenced vcxproj is gone), it MUST fix the overview
in the same pass instead of silently working around the drift.
