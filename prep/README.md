# Presentation and exam preparation (not part of the submission)

Private study material for Group 3. The graded submission is the code,
`USAGE.md`, `README.md` and `design.pdf` in the folder above.

| Folder | What it is |
|---|---|
| `guide/` | The complete code guide (`guide.pdf`, 136 pages): OS concepts, line-by-line walkthrough, concurrency design, examiner Q&A, practice modifications, what the kernel does, and the presentation/demo playbook |
| `guide-short/` | The short version of the guide (`guide-short.pdf`) |
| `presentation/` | The talk: `slides.pdf` (16 slides, FLAME Beamer theme) and `script.pdf` (running order, demo steps, one page of lines per speaker) |

## Rebuilding

Code listings in the guides are read straight from the source files two
folders up, so they always show the real code with real line numbers.

```sh
cd prep/guide        && pdflatex guide.tex  && pdflatex guide.tex
cd prep/guide-short  && pdflatex guide-short.tex && pdflatex guide-short.tex
cd prep/presentation && pdflatex slides.tex && pdflatex slides.tex
cd prep/presentation && pdflatex script.tex && pdflatex script.tex
```

The presentation folder carries its own copy of the FLAME theme (`*.sty`,
`logos/`), so it builds on any machine with TeX Live.

## Making a submission zip

`.gitattributes` marks `prep/` as `export-ignore`, so this produces a zip of
the submission only, without this folder:

```sh
git archive --format=zip --prefix=OS-Project/ -o ../OS-Project.zip HEAD
```
