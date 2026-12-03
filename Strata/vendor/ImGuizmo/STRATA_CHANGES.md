# Strata's copy of ImGuizmo

This folder is a copy of [ImGuizmo](https://github.com/CedricGuillemet/ImGuizmo) by Cedric Guillemet (MIT, `LICENSE`)
at upstream commit `18cef5e031d8c6973d80284c67f60549fafd78c1`, committed instead of a submodule because Strata changes
it. Every change is listed below and marked `// Strata:` in the code. To upgrade, take the new upstream files, re-apply
each change (dropping those upstream made its own), update the commit here and in `ThirdPartyNotices.md`, and run the
gizmo tests (`Editor.UI.Gizmo`) with the editor's other UI tests (Docs/DeveloperGuide.md, "Working with third-party
code").

## Changes

1. **Only what the editor builds.** The copy keeps `src/ImGuizmo.h`, `src/ImGuizmo.cpp` and `LICENSE`; upstream's other
   widgets (sequencer, curve and graph editors), examples, documentation and build files are left out.
