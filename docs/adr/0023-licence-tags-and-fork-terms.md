<!-- Copyright (c) 2026 D-Ogi -->
<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# ADR 0023: licence tags in each file, and the terms of the forks

Status: Proposed, 2026-12-23.

This decision gives each file of the project and of its five forks a licence that the file states itself.
It also writes the terms that go with the licence.
They are the additional permission for the Direct3D 12 engine and the additional terms of the EFI loader and of the TPM module.
They are also the permission for videos and reviews, the rule for the name and the pictures, and the terms of a contribution.
The licensor decided these texts on 2026-12-22.

It replaces point 6 of [ADR 0017](0017-graphics-stack-direction-after-m12.md), which offered the changes of this project in the Mesa fork under the MIT terms of Mesa.
It keeps [ADR 0004](0004-polyform-noncommercial.md): the project licence stays the PolyForm Noncommercial License 1.0.0.

## Context

The driver is one program in six repositories.
The main repository is under the project licence.
The other five are forks of projects with their own licences: Mesa (MIT), DXVK (zlib), vkd3d-proton (LGPL 2.1), dxil-spirv (MIT) and dxbc-spirv (MIT).

Five facts made the licence of our own work unclear.

First, at commit `8da326473b` 602 files of the main repository said `SPDX-License-Identifier: MIT`, and most of them held no content of another author.
They are files of this project with the tag of the file that their author started from.

Second, at that commit 4,296 files of the main repository said nothing at all.
A reader had to find `LICENSE.md` and assume that it covers them.

Third, our changes in the forks took the terms of each fork.
In Mesa that is MIT and in DXVK that is zlib.
Any company could thus take the user-mode driver of this project at no cost.
ADR 0004 decided the opposite for the same code in the main repository.

Fourth, the LGPL adds a duty that this project did not meet.
Point 2b asks that each changed file says that it is changed, and when.
At least 30 of the changed files of the vkd3d-proton fork had no such notice.

Fifth, the EFI loader and the TPM module need terms that the project licence alone does not give.
They boot a machine and they hold a TPM.
A reader must know what happens to the keys and the measurements, and what the author does not permit there.

## Decision

### A file of ours names its own licence

A file that holds only our content carries two lines: the copyright line of the licensor and one SPDX identifier.

| Repository | Identifier of a file of ours |
|---|---|
| `amdgpu-wddm` | `PolyForm-Noncommercial-1.0.0` |
| `mesa-amdgpu-wddm` | `PolyForm-Noncommercial-1.0.0` |
| `dxvk` | `PolyForm-Noncommercial-1.0.0` |
| `vkd3d-proton` | `LGPL-2.1-or-later` |
| `dxil-spirv` | `LGPL-2.1-or-later` |
| `dxbc-spirv` | `PolyForm-Noncommercial-1.0.0` |

A file of ours in `tools/efi` or `driver/tpm` of the main repository carries `PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM`, because the additional terms of `LICENSE-EFI-TPM.md` apply there with the project licence.

A file of ours that holds a block of another author carries both copyright lines and the permission text of that author.
Its identifier is one expression, such as `MIT AND PolyForm-Noncommercial-1.0.0`.
The licence of the other author comes from the file that the block comes from.
The tool writes no licence name that no file states.

There is no choice of two licences in one file.
A reader of a file knows the terms of that file without a second question.

### A file of another author with our changes

Such a file keeps the notice and the licence of its author, byte for byte.
It gets one comment line under them, and no second SPDX identifier.
A second identifier would say that our licence covers the file of the author.
That is not true, and the licence of the author does not permit it.

In Mesa, DXVK and dxbc-spirv that line says that the changes are under the project licence.
In vkd3d-proton and dxil-spirv it says that they are under the GNU LGPL.
That line also holds the first and the last date of a change of the content.
The dates come from the commits that change the content of that file.
A commit that writes a licence line gives no date, so a licence run does not move them.

A file that holds no content of ours is not touched.

### Formats without a comment

Some files cannot hold such a comment: their format has none, a hash covers their bytes, or a generator writes them.

A changed file of another project whose format has no comment, such as strict JSON, takes a file `<name>.license` beside it with the same line.
REUSE specification 3.3 defines that form, and the gate fails when such a file has no file beside it.

One `REUSE.toml` at the root of each repository names the files whose bytes must not change at all.
A picture is such a file, an SVG picture included, because the repository keeps the files of `docs/media` as binary content.

A submodule pointer gets no notice.
The `NOTICE` of the fork names the repository and the commit of each pointer, and the gate compares that list with the pointers of the tree.

### The forks

The changes of this project in the Mesa and DXVK forks are under the project licence from the revision that adds `NOTICE` to each one.
Every earlier revision keeps the terms of the fork for those changes, which covers every release up to and including `tester.39v10`.
Nothing takes those terms away from anybody who already has such a revision.

If the Mesa project wants a change of ours, it can have that part under MIT after a decision of the licensor. That is a decision for each request, not a standing offer.

### The permissions that go with the licence

`NOTICE` of the main repository holds four texts beside the two Required Notice lines.

The first is the additional permission that the LGPL needs.
Nothing in the project licence limits the rights that the LGPL gives for `amdgpu_wddm_vkd3d.dll` and `amdgpu_wddm_vkd3d32.dll`.
A reader may replace the engine with a changed version.
For that purpose a reader may also change the programs of this project that load the engine, and read those programs to debug the change.
Without that sentence the project licence and the LGPL would contradict each other in the same package.

The second points at `LICENSE-EFI-TPM.md`, which holds the additional terms of the EFI loader and of the TPM module.
`LICENSE.md` points at the same file in one sentence under the licence text.

The third permits videos, streams, reviews and benchmarks of this software, and money earned with such a work.
It also says which use needs a paid licence.
Those uses are the sale of devices or of system images, paid support, and the use by a company for its own business.
It takes nothing away from the `Noncommercial Organizations` section of the licence, so a school, a university, a charity or a government institution keeps its free use.
The contact for a paid licence is the GitHub profile of the author, and no private mail address stands in any of the six repositories. The package fields of `REUSE.toml` carry the public noreply address of that GitHub account, which REUSE asks for.

The fourth says that the licence covers the code and not the name, the logo or the pictures of the mascot.
An unchanged copy may carry them.
A changed version says who changed it and does not use the logo or the mascot as its own mark.

### The terms of a contribution

`CONTRIBUTING.md` of the main repository and a file of ours in each fork state one grant.
The licensor may use, change, distribute and relicense a contribution under any terms.
"Relicense" includes paid commercial licences and the licences of the upstream projects, so a change can go to Mesa or to the Linux kernel.
The contributor keeps the copyright.
The pull request template of each repository holds one box that records this consent.
A grant that nobody records is a grant that nobody can prove.

### The table of the package

The package carries `CONTENTS.md`, with one row for each file.
A row names the role of the file and its version.
It also names the licence of the work of this project in it, and the commit it was built from.
`tools/release/package_contents.py` writes it out of two records that the release already holds.
The first is `tools/release/release-sources.json`, which names the repository and the commit of each built file.
The second is `manifest.json` of the package, which names the version, the role and the hash of each file.
The licence names come from `licence_tags.toml` through the release name of each repository, so no second list of licence names exists.

The check of that document reads nothing but the package.
Each row must name a file that the package holds.
Each licence text must be in `licenses/` of the package, and each commit must stand in the repository table of the same document.
The commit is not asked of GitHub: a check that needs the network is a check that fails on a train.
`build-release.ps1` runs the check on every package that it writes.
The test of the tool breaks one link at a time, in a small package of its own.

### One tool, one data file, one gate

`tools/quality/licence_tags.py` writes the headers, the `NOTICE` of each repository, the licence texts and the contribution documents.
Every text and every comment form is in `tools/quality/licence_tags.toml`, so a change of wording is a change in one place.
The tool finds the lines that it wrote before, by the marker of the repository.
A second run thus changes nothing, and a run after a changed text updates what the first run wrote.

`tools/quality/licence_origin.py` decides the class of each file and writes it to `tools/quality/licence_origin/<repo>.json`.
It is a separate tool because it reads Git history and needs minutes on Mesa, while a gate needs seconds.
The history tells who put a file into a fork, and not who wrote the lines in it.
A file whose own text names another author is thus mixed, whatever the history says, and it keeps the notices that it has.
A merge is a change: content that a merge of ours keeps against the upstream side of that merge is content of ours.

Every file gets a record, the files of ours included.
A file without a record stops the tool with an error before it writes anything.
Without that rule a file that the scan did not look at would take the licence of this project in silence.
That is the one fault that a licence tool must not have.

`tools/quality/pdb_sources.py` reads the PDB of a built binary and lists the source files that the linker took.
A list from the Meson files answers a different question, because it says what the build system could compile.
The path of a source file is not enough on its own.
An engine comes into a fork as a submodule.
The same path is then in a work tree and at the commit that the branch pins, and the two hold other bytes.
The tool writes the chain of submodules and the commit of each pin, and the check reads the file at that commit.
A check that reads the work tree instead reports a change of ours that the binary does not hold.

The step that reads the real inputs is `tools/quality/engine_licence.py`, and `tools/release/build-release.ps1`
runs it on every release.
It takes the sources record of the build, which names each built file, the directory it came from, and the commit of
the repository that it was built from.
That commit is where the step starts: it reads the submodule map of the build record and follows the gitlinks from
that commit, so the commit of each repository is the commit that this binary holds and not the branch of today.
The files of each repository are the files of that commit, because a branch that renames or removes a file after the
build still holds it in the binary.
The PDB of the engine stands next to its DLL, and the step reads the PDB of each architecture of the release.
It writes the same inventory for the engine of Direct3D 11, which the terms of DXVK allow to carry the project
licence, so that inventory is a list and not a refusal.

The step refuses a missing PDB, a sources record with no engine in it or with one architecture of it, a repository of
the engine whose commit no checkout holds, a build record without the commit of the engine, a binary whose list holds
no file of ours, and a source path that lies in a repository of ours that no checkout of the run answers for.
The last two keep the list honest: a list that is not the list of the binary says nothing about the licence of what
the linker took.
A gate run has no release build and therefore no such PDB, which is why the planted faults of the step stand in its
own tests.

`tools/quality/fork_licences.py` answers the other half of that question.
The classification of a fork is written at one commit, and nothing made that commit the commit of the package.
The step holds the commit of the build against the checkout and against the classification, and refuses a checkout
that stands elsewhere, a change that is not committed, and a classification of another commit.
Then it runs the check of that fork on that checkout.

The `licence-tags` gate of `tools/quality/quick.ps1` fails on:

- a file of ours without an identifier, or with a wrong one.
- A file of ours without the copyright line of the licensor.
- A file of another author with a change of ours and no change line.
- Such a file with a date older than the last change of its content.
- A file without a record in the classification.
- An entry of `REUSE.toml` that matches no file, or a `<name>.license` file with no file beside it.
- A source file of the Direct3D 12 engine that carries the project licence, as an identifier or in a change line.
- Such a file whose pinned commit no work tree holds, because then the gate cannot say what the binary holds.
- A notice, a licence text or a contribution document that is not the text of the data file.

The second gate row runs ten negative controls.
Each one builds a small repository with one fault and asks the check to find it.
A check that passes a broken tree is not a gate.

## Alternatives

| Alternative | Why not |
|---|---|
| Keep MIT for our changes in Mesa (ADR 0017, point 6) | The same code is noncommercial in the main repository and free in the fork. A company takes the fork. |
| PolyForm Strict for everything | It forbids changes and redistribution, so no fork and no outside contribution could exist. |
| AGPL for everything | It permits commercial use, which is the one thing that ADR 0004 decided against. |
| A second identifier of ours in a changed file of another author | It says that our licence covers that file. The licence of the author does not permit it, and a reader cannot tell which part is which. |
| Two licences in one file, as `A OR B` | A reader must choose, and a tool that reads the tag cannot say what the file is. Each repository now names one licence for a file of ours. |
| Tags only in `REUSE.toml`, no comment in any file | One table at the root is less work and fits REUSE. A file that travels alone then carries nothing. A header in a bug report, a vendored copy of one file, or a patch in a mail says nothing about its terms. The 602 wrong MIT tags would also stay, because nothing in the tree would contradict them. `REUSE.toml` stays for the files that cannot hold a comment. |
| A tag in every file and no `REUSE.toml` | JSON has no comment, a picture has none, and a hash covers the bytes of a fixture. Those files would stay without a statement. |
| The table of the package as more columns of `THIRD-PARTY.md` | One document, and that document already pairs each file of the package with the licence texts of the code of other projects inside it. Its question is another one. A reader who asks what the package holds would read a wide table of which most rows are about other people's code. The generator would also have to keep two kinds of row right at once. |
| The table of the package in the repository only | A reader of the zip holds no repository. The table says what the files in their hands are, so it travels with them. |
| A mail address as the contact for a paid licence | An address in a public repository is an address that every machine reads. The GitHub profile of the author is the one contact. |
| The terms of the EFI loader and of the TPM module inside `LICENSE.md` | `LICENSE.md` holds the text of the PolyForm licence. A project that changes a licence text makes a licence that nobody knows. The additional terms are a file of their own, and `LICENSE.md` points at it under the text. |

## Consequences

Every file of our own work in the six repositories names its licensor and its licence in its own text.
Some files cannot carry that line: their format holds no comment, a hash covers their bytes, or another program writes them.
Each of those files carries the statement in `REUSE.toml`, or in the `<name>.license` file beside it.
The check of each repository prints how many files it read, the class of each one and the form that each one takes.
A count in this document would be the count of one day, so the check is the place to read it.
The mechanical commit of each repository changes licence comment lines alone: the diff of that commit against its base holds no other line.
A later commit of this work changes more than comment lines, and its own message says what it changes.

A reader of a single file now sees its terms.
A company reading the Mesa fork sees that the user-mode driver of this project is not free for it.
The earlier MIT tag said the other way round.

The gate costs two more rows in `quick.ps1` and three more steps in a release build.
The steps of the release read what the package holds: the inputs of the two engines, for both architectures, the
licence check of each fork at the commit that the package is built from, and the table of the package itself.
A new file without a tag stops a build, which is the point.

The classification of each file is a record.
Somebody can read it and argue with it, file by file, instead of with a claim about a whole tree.
Where the origin of a file is not certain, the record says so and the file keeps the notice of the other author.
Some files hold a copyright line of another author and name no licence of that author.
The check prints them, so that a person can read them.

This is an engineering decision about which text goes in which file. It is not legal advice, and the first agreement with a company needs a lawyer to read these texts.
