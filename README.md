# omatex

A local LaTeX editor for Omarchy, in the spirit of Overleaf: the source on
the left, its PDF on the right, rebuilt with `latexmk` a moment after you stop
typing. It starts from [Omawrite](https://github.com/omacom/omawrite) (MIT),
Omarchy's Markdown writer, and keeps its look, theme and keyboard feel.

![omatex with a document on the left and its PDF on the right](docs/screenshot.png)

## What it does

- LaTeX colouring: commands, environments, math (`$…$`, `\[…\]`,
  `equation`, `align`, …), comments, and section titles.
- Auto-save and build: every pause in typing saves and compiles with
  `latexmk`, pdfLaTeX by default, XeLaTeX when the document loads `fontspec`,
  `unicode-math` or `polyglossia`, or whatever `% !TEX program = …` names.
- The main file is found for you: the file itself if it has a
  `\documentclass`, the one a `% !TEX root = …` line names, or the document
  in the folder (or the one above) that includes it.
- Auxiliary files go to a hidden `.omatex` folder; the PDF and its SyncTeX
  data land next to the main file.
- Errors, warnings and bad boxes are listed above the PDF, each with its
  file and line; clicking one goes there, in whichever file of the project it
  is, and the lines they point at are tinted in the editor.
- After each build `chktex` reads the sources and its advice (dashes, quotes,
  ellipses, a tie before `\ref`) is listed as suggestions, with a blue dot.
- The ⋯ menu above the PDF recompiles from scratch, clearing the auxiliary
  files, and picks the engine: pdfLaTeX, XeLaTeX, LuaLaTeX, or automatic
  (a `% !TEX program` line, or XeLaTeX when the preamble loads `fontspec`,
  `unicode-math` or `polyglossia`), remembered per main file.
- SyncTeX both ways: Ctrl+. marks in the PDF what the caret's line made, and
  Ctrl+click (or a double click) on the PDF opens the line that made it.
- Completion while typing inside `\ref{…}` (and `\eqref`, `\cref`…), `\cite{…}`
  (natbib and biblatex too, from the project's `.bib` files), `\begin{…}`,
  `\input{…}` and `\includegraphics{…}`.
- Right click on a `.tex` file in the tree to make it the main file of its
  folder, for chapters the automatic search cannot place.
- Starting templates: `/doc` (a minimal article) and `/slides` (minimal
  beamer), also offered by Ctrl+T in an empty document; both compile without
  a warning.
- LaTeX tips (Ctrl+T) for where the caret is: in a formula, a list, a table,
  a figure, the preamble or the text; choosing one writes it at the caret,
  around the selection if there is one.
- `/` snippets for environments, figures, tables and math; Enter continues
  `\item` lists and closes a `\begin{…}` with its `\end{…}`.
- Paste an image (Ctrl+V), or drop image files on the text: they go to a
  `figures` folder next to the main file (GIF, WebP and the like as PNG) and
  a `figure` with its `\includegraphics`, caption and label is written where
  the caret is, or just the picture inside a figure already there.
- Symbol palette (Ctrl+M): Greek letters, relations, operators, arrows,
  logic and sets, accents and delimiters, searchable by name in English or
  Italian ("alpha", "freccia", "reali"); a symbol goes in as its command,
  inside `$…$` when the caret is in the text, and says which package it needs.
- Folding: the arrows left of the text fold an environment (all but its
  `\begin` and `\end` lines) or a section (up to the next as high), and a
  pill says how many lines are hidden; Ctrl+Shift+F folds or unfolds where
  the caret is, Ctrl+Shift+A unfolds everything. Folds only hide: the file
  keeps every line, the arrow keys step over a fold, and a search, a jump or
  an edit that reaches hidden lines opens it.
- Outline (Ctrl+Shift+O): the project's chapters and sections in reading
  order, through its `\input` files, under the tree when both are open; the
  one the caret is in stands out, and a click goes there.
- File tree (Ctrl+\\), integrated terminal (Ctrl+J) and git commands (Ctrl+H).

## Shortcuts

| Keys | Action |
|---|---|
| Ctrl+E | Show or hide the PDF |
| Ctrl+Enter | Compile now |
| Ctrl+. | Show the caret in the PDF |
| Ctrl+T | LaTeX tips |
| Ctrl+Shift+O | Outline |
| Ctrl+M | Symbol palette |
| Ctrl+Shift+F / Ctrl+Shift+A | Fold or unfold here / Unfold all |
| Ctrl+click on the PDF | Go to the source |
| Ctrl+B / Ctrl+I | `\textbf{…}` / `\emph{…}` |
| Ctrl+K | `\href{…}{…}` |
| Ctrl+F / Ctrl+R | Find / Find & Replace |
| Ctrl+/ | All shortcuts |

## Requirements

Qt 6 with QtQuick.Pdf (part of `qt6-webengine` on Arch), `qmltermwidget`,
and a TeX distribution with `latexmk`: `texlive-basic` and `texlive-binextra`
at least, plus `texlive-latex`, `texlive-latexrecommended`,
`texlive-fontsrecommended`, `texlive-pictures` and `texlive-langitalian` for
the `/doc` and `/slides` templates; `texlive-full` for everything.

## Build

```bash
bin/build
bin/test
bin/install-local
```
