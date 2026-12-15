# Contributing to pun.ktu.red/3

Thanks for wanting to help.

## Questions, ideas, bugs

Ask questions, suggest ideas and report bugs in
[Discussions](https://github.com/unreliable-mirrors/pun.ktu.red.3/discussions)
(Q&A, Ideas, Bug reports). Issues are our working tracker: we open them
ourselves, from a discussion once a bug is confirmed or an idea is taken on.
Security problems, and anything involving your personal files, go privately
through [SECURITY.md](SECURITY.md).

## Issues first

Before you start on a change, comment on its issue (or ask in Discussions if
there is none), so we can agree on what to build first. Design decisions are written down as ADRs in
the docs repo; one issue is one feature or one concern.

## Building and testing

Windows, MSVC: see the [README](README.md) for the build. Before you open a
pull request, build both presets (`cmake --build --preset release` and
`cmake --build --preset debug`) and run, from PowerShell in the repo root:

```powershell
ctest --preset release -L fast; if ($?) { ctest --preset debug -L rt-guard }
```

Code that runs on the audio thread follows the real-time rules (ADR 0003): no
allocation, no locks, no I/O, no waiting. The engine (`engine/`) stays
portable: no UI, OS or device code.

## Licence

The code is licensed under **AGPL-3.0-only** (see [LICENSE](LICENSE));
copyright unreliable-mirrors. Each source file starts with its SPDX header.

## Contributor licence agreement

Before we can merge your first pull request, you sign the
[contributor licence agreement](CLA.md) (based on the Harmony HA-CLA-I).
You keep the copyright in your work; you grant unreliable-mirrors and its
successors and assigns a copyright and patent licence, including the right to
relicense, and the work stays available under the project's licence too. CLA
Assistant asks for the signature automatically on your first pull request:
follow the link in its comment and sign with your GitHub account. You sign
once; it covers your later pull requests.

## Work you don't own

Submit as your own only work whose copyright you own. If a pull request
includes work by someone else (copied code, a library, a sample, an image),
say so in the pull request: name the work, its author and its licence, and
mark it "Not a Contribution". We then decide whether it can be included
(and list it in `THIRD-PARTY-NOTICES`).
