cursespp
========

A terminal library for **Project Gutenberg books** (plain text and EPUB) with a
**Norton Commander style** browser, and a **lecture presenter** that shows
ASCII/ANSI art or pictures next to text and **math**, while **narration** plays.

A narrated slide lecture is mostly a voice over still pictures. cursespp
stores the slides as a few KB of text and art and only the voice as audio, so
an hour-long lecture is about 11–21 MB instead of hundreds of MB of video. Ship
the slides alone (kilobytes) and the receiver can generate the voice locally.

```
 cursespp  ·  Books  ·  Lectures  ·  ASCII/ANSI art                       21:07
╔═════════════ ~/library ══════════════╗╔═════════════ Quick view ═════════════╗
║/..                           UP--DIR ║║ Lecture: The Quadratic Formula       ║
║/art                          SUB-DIR ║║ Author:  cursespp demo lecture       ║
║≡book.epub                       1756 ║║ Slides:  7   narrated: 0 (0 audio)   ║
║▶quadratic.slides                2171 ║║                                      ║
║                                      ║║   1   The Quadratic Formula          ║
║                                      ║║   2   What is a quadratic?           ║
║                                      ║║   3   Completing the square          ║
║                                      ║║   4   The formula                    ║
║                                      ║║   5   Worked example                 ║
║                                      ║║   6   Beyond the formula             ║
╟──────────────────────────────────────╢║   7   Thank you                      ║
║quadratic.slides      2026-12-06 21:06║║                                      ║
╚══════════════════════════════════════╝╚══════════════════════════════════════╝
~/library>  voice: none (install espeak-ng or piper, or set tts_engine = api)
1Help   2Setup  3Open   4Info   5Build  6Narrate7Filter 8Hidden 9QView  10Quit
```

Features
--------

* **Reader:** Gutenberg `.txt` (licence boilerplate removed, hard-wrapped
  prose reflowed, verse kept, chapters detected), `.epub` (EPUB 2 and 3, TOC
  titles), `.html`, `.md`. Bookmarks per book, chapter TOC with type-to-filter,
  search across chapters, adjustable width, three themes (NC blue, dark,
  paper). **F5 reads the book aloud** page by page and turns the pages for you.
* **Browser:** dual panels, Tab to switch, colour-coded file types, F9 quick
  view (book TOC, lecture slide list with narrated ♪ marks, art and pictures
  drawn in the panel).
* **Presenter:** slides with ASCII art, **ANSI art** (DOS CP437 `.ans` with
  SAUCE and iCE colours, or modern UTF-8/256-colour), **pictures** (colour
  half-blocks, coloured ASCII or mono), Markdown text, and **TeX math rendered
  as Unicode text**. Narration audio per slide, pause/resume, autoplay,
  overview, live TTS.
* **Speech:** espeak-ng, piper (natural offline voices), any OpenAI-compatible
  `/audio/speech` server (local Kokoro-FastAPI, OpenAI, DeepInfra, …) or your
  own command. Math is **spoken properly** ("x equals the fraction minus b plus
  or minus the square root of b squared minus 4 a c, over 2 a").
* **LLM narration:** `cursespp narrate` asks any OpenAI-compatible chat model
  to write a spoken script per slide, saved as editable text files, which
  `cursespp build` then turns into MP3/Opus.
* **Backward compatible:** the original metafile (one art file per line) still
  works: `cursespp meta.txt`.

Build
-----

```sh
# Debian / Ubuntu / Mint
sudo apt install build-essential libncurses-dev zlib1g-dev
# Tiny Core
tce-load -wi compiletc ncursesw-dev zlib_base-dev

make            # -> ./cursespp  (about 230 KB)
sudo make install
```

Optional programs, each enabling one feature:

| Program | Enables |
|---|---|
| `espeak-ng` or `piper` | text-to-speech offline |
| `ffmpeg` (or `lame` / `opusenc`) | MP3/Opus encoding; ffmpeg also decodes pictures |
| `mpg123`, `ffplay`, `mpv`, `play` or `aplay` | audio playback |
| `curl` | LLM narration and speech APIs |
| ImageMagick | pictures, if ffmpeg is missing |

`cursespp config` shows what was found.

Quick start
-----------

```sh
cursespp                                # browse the current directory
cursespp ~/books/moby-dick.txt          # read
cursespp examples/quadratic.slides      # present the demo lecture
cursespp math '\int_0^1 x^2\,dx = \frac{1}{3}' -s
```

```
1
⌠          1
⎮ x² dx = ───
⌡          3
0

» the integral from 0 to 1 of x squared d x equals 1 over 3
```

Making a narrated lecture
-------------------------

```sh
cursespp narrate quadratic.slides     # optional: LLM writes quadratic.audio/NNN.txt
cursespp script  quadratic.slides     # check what will be spoken
cursespp build   quadratic.slides     # TTS -> quadratic.audio/001.mp3 ...
cursespp present quadratic.slides -a  # autoplay
cursespp pack    quadratic.slides     # quadratic.tar.gz to share
```

`build` is incremental: only slides whose text or voice changed are
re-synthesised.

### The `.slides` format

```
% title:  The Quadratic Formula
% author: Sandeep Mathew
% set tts_engine = piper            (any setting, for this lecture only)

--- What is a quadratic?
@art art/parabola.txt               ASCII or ANSI art
@layout left                        auto left right top bottom full text
A *quadratic* has the form $ax^2 + bx + c = 0$.

- Its graph is a **parabola**
- It has at most two real roots

--- The formula
@say Here is the formula every student remembers.
$$ x = \frac{-b \pm \sqrt{b^2 - 4ac}}{2a} $$

--- Beyond
@image art/mandelbrot.jpg            pictures: png jpg gif webp ...
@mode blocks                         blocks | ascii | mono
@wait 8                              seconds, when there is no audio
```

Other directives: `@audio file`, `@split 40`, `@title`, and
`@begin art` … `@end` / `@begin say` … `@end` blocks. The spoken text for a
slide comes from `@say`, then `name.audio/NNN.txt`, then the slide's own text.

### Math

The TeX subset covers `\frac \binom \sqrt[n]{}`, `^ _ '`,
`\sum \prod \int \oint \lim \max` with limits, `\left( \right)` and
auto-growing `( )` and `| |`, `pmatrix bmatrix vmatrix Bmatrix cases aligned`,
`&` / `\\` alignment, Greek letters, relations, arrows, set theory,
`\mathbb \mathcal \text \hat \bar \vec \dot \overline`. Use `$...$` inline and
`$$...$$` for display.

Voices
------

Write a documented config with `cursespp config --write`
(`~/.config/cursespp/config`). Some setups:

```ini
# offline, natural (download a voice from the piper-voices collection)
tts_engine  = piper
piper_model = ~/.local/share/piper/en_US-lessac-medium.onnx

# local Kokoro-FastAPI server (docker run -p 8880:8880 ...)
tts_engine = api
api_base   = http://localhost:8880/v1
api_model  = kokoro
api_voice  = af_bella

# DeepInfra / OpenAI speech (key read from the named environment variable)
tts_engine  = api
api_base    = https://api.deepinfra.com/v1
api_key_env = DEEPINFRA_API_KEY

# LLM that writes the narration scripts
llm_base    = https://api.deepinfra.com/v1/openai
llm_key_env = DEEPINFRA_API_KEY
llm_model   = deepseek-ai/DeepSeek-V3

audio_format  = opus     # smaller than mp3 for speech
audio_bitrate = 24k
```

Any key can also be set as an environment variable,
e.g. `CURSESPP_TTS_ENGINE=espeak cursespp build x.slides`.

Keys
----

| Browser | | Reader | | Presenter | |
|---|---|---|---|---|---|
| Tab | switch panel | PgDn/Space | next page | → Enter | next slide |
| Enter/F3 | open | ] [ | next/prev chapter | ← | previous slide |
| F4 | info | F9 / t | contents | Space | pause/resume |
| F5 | build audio | F7 / | search, F8 n next | a | autoplay |
| F6 | LLM narration | F5 | read aloud | o | overview |
| F7 | filter | F2 | theme | t | show script |
| F9 | quick view | + − | width | i | image style |
| a | present with autoplay | p | pause speech | v | live voice |
| r | read a book aloud | q | back (place remembered) | q | quit |

Project layout
--------------

```
src/         C sources (Allman style; Doxygen Name/Description/Inputs/Outputs per function)
docs/        DESIGN.md - design decisions;  `doxygen` writes docs/html here
examples/    quadratic.slides demo lecture with ASCII, ANSI and picture slides
cursespp.c   the original 2013 newt version, kept for reference
Doxyfile     documentation build;  .clang-format  code style
```

Files used at run time: `~/.config/cursespp/{config,bookmarks}` and
`~/.cache/cursespp/cursespp.log`, which logs the output of external tools.

License
-------

All rights waived, public domain. Written by Sandeep Mathew.
