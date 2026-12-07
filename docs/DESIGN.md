# cursespp design notes

This document explains *why* cursespp is built the way it is. The API is
documented in the source (Doxygen; run `doxygen` in the project root to get
HTML in `docs/html/`). Read this first, then the `@file` comment at the top of
each `.c` file, which tells the story of that module.

## 1. Goals

1. **A library on old computers.** Read Project Gutenberg texts and EPUBs on
   machines that can't run a modern browser (the Tiny Core recycling target).
   That means a single C binary, tiny runtime dependencies, and nothing that
   needs X11 or a GPU.
2. **Lectures that are mostly text.** A narrated slide lecture is a voice over
   mostly still pictures. Storing it as video wastes almost all of its bytes on
   re-encoding the same frame. cursespp stores the slides as text and art, and
   only the voice as audio.
3. **Accessible by default.** Anything on screen can be spoken: books (read
   aloud page by page), slides (narration) and math (converted to words).
4. **Keep the original idea.** The 2013 `cursespp` showed a list of ASCII-art
   files one by one. That still works: the old metafile format loads unchanged.

## 2. Size budget: why this beats video

| Content of a 60-minute lecture        | Typical size         |
|---------------------------------------|----------------------|
| 1080p screen-recording video          | 300 MB – 1 GB        |
| 720p low-bitrate video                | 100 – 250 MB         |
| cursespp: slides + ANSI/ASCII art     | 20 – 100 KB          |
| cursespp: narration, MP3 48 kbit/s    | ≈ 21 MB              |
| cursespp: narration, Opus 24 kbit/s   | ≈ 11 MB              |

The narration is about 99% of a cursespp lecture. That leads to two decisions:
`audio_format` and `audio_bitrate` are settings (Opus at 24 kbit/s is fine for
speech), and lectures can ship *without* audio at all. The receiver runs
`cursespp build` with whatever voice they have, or presents with live TTS
(`v`). Then the whole lecture is kilobytes.

## 3. Architecture

```
            ┌──────────────── main.c (CLI dispatch) ────────────────┐
            │                                                       │
   browser.c (NC panels) ──► reader.c   presenter.c   viewer.c      │ build / narrate /
            │                   │           │            │          │ say / math / pack
            └─────────── ui.c (themes, boxes, dialogs, grid drawing)┘
                                │           │            │
   ┌────────────────────────────┼───────────┼────────────┤
   │ book.c (txt/epub/html/md)  │ slides.c  │ grid.c (ANSI/CP437, images)
   │   zip.c (EPUB container)   │           │
   └──────────────┬─────────────┴─────┬─────┘
                  ▼                   ▼
          doc.c (styled text → lines; markdown-lite; speech script)
                  │
          mathtext.c (TeX → Unicode boxes / one-line text / words)
                  │
          tts.c (espeak, piper, API, cmd; LLM chat; players)   config.c
                  │
          util.c (strings, UTF-8, files, processes, JSON)
```

Dependencies only point downwards. The three screens never touch file formats,
and the format loaders never touch curses. That's why `cursespp info`,
`script`, `math` and `build` work without a terminal UI.

## 4. Key decisions

### 4.1 C99 + ncursesw + zlib, everything else optional

* **Why C.** It matches the original program and the systems focus of the
  project. It builds anywhere there's a compiler, including Tiny Core's
  `compiletc`. The binary is about 230 KB.
* **Why ncursesw, not newt.** newt builds forms and dialogs. A reader and
  presenter need free-form drawing, 256 colours and wide characters (ANSI art,
  math, accented text). ncursesw does all of that and is on every Unix.
* **zlib** is only for EPUB (deflate). It's on essentially every system.
* **Everything else is a program we run, not a library we link:** espeak-ng,
  piper, ffmpeg/lame/opusenc, curl, players, ImageMagick. A missing program
  disables one feature with a clear message instead of failing the build.
  `have_prog()` drives every "auto" setting.

### 4.2 One intermediate text format ("styled text")

Every source (Gutenberg text, EPUB XHTML, HTML, Markdown, slide bodies) is
converted to *styled text*: one paragraph per line, prefixed by a style letter
(`P` paragraph, `H` heading, `Q` quote, `L` list item, `R` preformatted,
`C` centred, `M` display math). Upper case starts a block, lower case
continues it.

* One layout engine (`doc_layout`) serves the reader and the presenter.
* A chapter is just a string. It is cheap to keep, search (`strcasestr` on the
  raw text before laying out) and re-wrap on resize.
* Each display line records the paragraph it came from. **Bookmarks store
  (chapter, paragraph)**, not a screen line, so your place survives a change of
  window size or text width.

A DOM would be more general, but nothing here needs more than block structure.

### 4.3 Gutenberg plain text is cleaned up by heuristics

Plain `.txt` is the most common Gutenberg format and also the messiest. The
rules, chosen to fail safe:

* **Encoding:** valid UTF-8 is used as is, anything else is read as
  Windows-1252. This handles old files and smart quotes.
* **Boilerplate:** keep only what's between `*** START OF` and `*** END OF`.
* **Reflow:** join the lines of a paragraph *unless* a non-final line is short
  (< 45 columns) or lines are indented. Poetry, tables and contents lists look
  like that, and joining them would destroy them. Getting it wrong just shows
  the text as it is in the file.
* **Chapters:** a short paragraph starting with CHAPTER, BOOK, PART, ACT,
  STAVE, LETTER, … or a lone Roman numeral starts a chapter. The contents list
  at the front would otherwise make dozens of empty chapters, so a "chapter"
  under 250 bytes is merged backwards.

### 4.4 Our own ZIP reader for EPUB

`unzip -p` behaves differently across implementations (BusyBox on Tiny Core
is not Info-ZIP), and libzip is one more dependency. ZIP read from the end
(EOCD → central directory → local header) plus zlib's raw inflate takes about
100 lines. ZIP64 and encryption aren't supported, and EPUBs don't use them.

### 4.5 HTML by streaming tag scanner, not a parser

EPUB XHTML is usually clean, but books converted from other formats aren't.
The converter only tracks which block it is in and decodes entities. That
tolerates broken markup (no tree to unbalance) and runs in one pass.

### 4.6 Math: TeX in, Unicode boxes out, words for speech

* **Input is TeX.** It's what lecturers already write, and it reads well in
  a plain text file.
* **Output uses Unicode, not ASCII.** Box-drawing bars for fractions, the
  bracket pieces `⎛⎜⎝ ⎡⎢⎣ ⎧⎨⎩`, `⌠⎮⌡` for integrals and super/subscript
  characters (x², aᵢⱼ, Aᵀ). Every common terminal font has them, and they
  look far better than ASCII `/` and `^`.
* **Box-with-baseline layout** (the TeX model, scaled down to characters).
  Three operations do almost everything: `hcat`, `vstack`, `attach`.
* **Linear mode** for running text and titles: the same tree printed on one
  line (`(−b ± √(b² − 4ac))/2a`).
* **Speech from the same tree.** "the fraction minus b plus or minus the
  square root of b squared minus 4 a c, over 2 a". The commas give the TTS
  voice a pause at the end of a fraction or root, as a reader's eye would.
  Special cases make it natural: *squared*, *cubed*, *transpose*, *inverse*,
  *the absolute value of*, *from a to b*, *x if condition*.
* **Spacing classes** (ordinary, binary, relation, punctuation, function)
  follow TeX, so `a-b` gets spaces and `-b` doesn't.

### 4.7 Art and images become the same Grid

Plain ASCII art, ANSI art and pictures all become a `Grid` of
(character, fg, bg) cells in the xterm-256 palette. `ui_grid` draws any Grid,
so the presenter never cares where art came from.

* **One ANSI parser for two dialects.** Classic DOS `.ans` files are CP437,
  wrap at 80 columns (or the SAUCE width), use iCE colours and default to grey
  on black. Modern UTF-8 output from chafa and similar tools doesn't wrap and
  uses 256 or 24-bit colours. The dialect is detected automatically.
* **Images are decoded by ffmpeg/ImageMagick into a PPM pipe.** That avoids
  linking libpng and libjpeg, and handles every format those tools know.
* **Three image styles:** `blocks` (▀ with two pixels per cell, the richest
  picture a text terminal can show), `ascii` (coloured brightness ramp) and
  `mono` (works on the Linux console and on paper).
* **Colour pairs on demand.** curses has a fixed number of colour pairs, and
  a picture may use thousands of combinations. A hash cache allocates pairs
  lazily and recycles them when they run out. On 8- or 16-colour terminals,
  colours map to the nearest basic colour, with bold for bright.

### 4.8 Speech engines are a spectrum

| Engine | Quality | Needs | Typical use |
|---|---|---|---|
| `espeak` (espeak-ng) | robotic | ~2 MB, no model | always-available fallback, old PCs |
| `piper` | natural | a 20–60 MB `.onnx` voice, CPU | default for offline lectures |
| `api` | natural to studio-grade | an OpenAI-compatible `/audio/speech` server | Kokoro-FastAPI locally, or DeepInfra/OpenAI; `gpt-4o-mini-tts` accepts a style `api_instructions` |
| `cmd` | whatever you plug in | a command template `{in}` → `{out}` | flite, festival, Coqui, anything else |

* **One interface, `tts_synth(text, out)`.** The output extension picks the
  format. Local engines make WAV, which ffmpeg (or lame/opusenc) encodes as
  mono speech. API engines request the format directly.
* **Long text is chunked** at sentence boundaries (`api_chunk`, default
  3000 characters) and joined with the ffmpeg concat demuxer. MP3 can also be
  joined by plain byte concatenation.
* **"auto"** picks api if its key is set, else piper if a voice model exists,
  else espeak.

### 4.9 LLMs write scripts, not audio

"Use an LLM to generate the audio" is split into two replaceable steps:

1. `cursespp narrate` asks a chat model (`llm_base`/`llm_model`, any
   OpenAI-compatible endpoint: DeepInfra, OpenAI, llama.cpp server, Ollama's
   `/v1`) to write a spoken script for each slide. The model gets the lecture
   title, the slide's position, the previous slide and the slide text, with
   the math both in TeX and in words. Scripts are saved as `NNN.txt` next to
   the audio. **They are plain files you can read and edit**, so a
   hallucinated sentence never reaches the audio without a chance to fix it.
2. `cursespp build` speaks them with any TTS engine, including LLM-based
   speech models through the `api` engine.

What gets spoken for a slide, highest priority first: `@say` in the slide,
then `NNN.txt`, then the slide's own text with math in words.

### 4.10 Incremental builds

Each slide's audio has a `NNN.key` holding `fnv1a(narration text,
voice settings)`. `build` skips slides whose key matches, so editing one slide
re-synthesises one slide. Changing the voice rebuilds everything. Audio of the
same slide in an older format is removed so the presenter can't play a stale
file.

### 4.11 Processes: fork/exec, process groups, signals

* **No shell for text.** Narration text is written to a file and passed as an
  argument, never interpolated into a command line. User templates
  (`tts_cmd`, custom `player`) are the only shell use, and every substituted
  path is quoted.
* **API keys stay out of `ps`.** curl reads the Authorization header from a
  mode-0600 temp file (`-H @file`). The config file only stores the *name* of
  the environment variable holding the key.
* **Pause works with any player.** Each player or speaker runs in its own
  process group. Space sends SIGSTOP/SIGCONT to the group, which pauses
  mid-word with any player, without player-specific remote control. Stopping
  sends SIGTERM to the group, then SIGKILL.
* **Non-blocking speech.** `speak_async` forks a child that synthesises and
  then plays, so a slow engine never freezes the UI. The UI polls with getch
  timeouts (200 ms in the presenter, 250 ms while reading aloud).
* **Child output goes to `~/.cache/cursespp/cursespp.log`**, never to the
  curses screen.

### 4.12 Screens redraw completely

Every frame erases and redraws the whole screen, and curses' own diffing sends
only the changes to the terminal. With no partial-update bookkeeping there are
no stale-region bugs, and resize handling is just "lay out again".

### 4.13 Configuration is layered and self-documenting

Built-in defaults < `~/.config/cursespp/config` < `./cursespp.conf` <
`CURSESPP_<KEY>` environment variables < `% set key = value` in a lecture
header. One table holds each key, its default and its help text, and it
produces `cursespp config` output, so the docs can't drift from the code.

### 4.14 The lecture format is plain text

`.slides` is a plain text file (Markdown-like body, `---` slide breaks, `@`
directives, `%` header). It diffs well in git, can be written with any editor
or generated by a script or an LLM, and stays readable without cursespp.
Audio lives in a sibling `name.audio/` folder by convention, so slides rarely
need to name their audio files.

## 5. Style

* **Allman braces, 4-space indent, 100 columns**, enforced with
  `.clang-format` (`clang-format -i src/*.[ch]`).
* **Literate style.** Each `.c` file opens with an `@file` essay on the
  module's design. Each function has a Doxygen block with **Name,
  Description, Inputs and Outputs** (`@param[in]`, `@param[out]`,
  `@param[in,out]`, `@return`). Comments in the code explain *why*, and
  diagrams appear where a picture says it better (the radical, the ZIP
  layout).
* **Ownership.** A function returning `char *` returns a new heap string the
  caller frees. `const char *` returns are borrowed. `sl_push` and `add_chapter`
  take ownership of what they're given.
* **No NULL from allocators.** The `x*` functions exit on out-of-memory, so
  call sites stay readable.
* **Errors as messages.** Loaders fill a caller-provided `err` buffer with
  something a person can act on ("install ffmpeg or ImageMagick to show .png").

## 6. Known limits and next steps

* No bidirectional text or complex-script shaping. Terminals don't do it well
  either.
* Math is a TeX *subset* (no `\newcommand`, arrays of arrays, or commutative
  diagrams). Unknown commands are shown by name rather than dropped.
* Images need ffmpeg or ImageMagick, except PPM/PGM.
* Possible next steps: a `sixel`/kitty image mode for terminals that support
  real pixels; word-highlighting during read-aloud; per-slide timestamps in a
  single audio file; an `export` that renders a lecture to MP4 for sites that
  only accept video.
