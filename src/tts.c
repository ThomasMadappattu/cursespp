/**
 * @file    tts.c
 *
 * Speech: text-to-speech engines, LLM narration and audio playback.
 *
 * Why audio files instead of video?  A narrated slide lecture is mostly a voice
 * over a still picture.  Video codecs spend their bits re-encoding that picture
 * 25 times a second; here the picture is a few KB of text/ANSI art drawn by the
 * terminal, and only the voice is stored - speech compresses to roughly
 * 0.2-0.4 MB per minute as 48 kbit/s MP3, or less as Opus.  An hour-long
 * lecture becomes ~15 MB instead of hundreds of MB.
 *
 * Engines (config key tts_engine), all producing a WAV that is then encoded:
 *
 * @verbatim
 *     espeak  espeak-ng: tiny and offline, robotic but always available
 *     piper   piper neural voices: natural, offline, fast on a CPU
 *     api     any OpenAI-compatible POST /v1/audio/speech server - local
 *             Kokoro-FastAPI, OpenAI (tts-1, gpt-4o-mini-tts with style
 *             instructions), DeepInfra and others; returns MP3/Opus directly
 *     cmd     a user command template with {in} and {out}
 *     auto    api if its key is set, else piper if a model exists, else espeak
 * @endverbatim
 *
 * Long texts are split at sentence boundaries for the API (servers cap input
 * length) and the pieces joined with ffmpeg's concat demuxer, or by simple byte
 * concatenation for MP3, which is frame-based and tolerates it.
 *
 * LLM narration uses any OpenAI-compatible POST /chat/completions endpoint to
 * write a script per slide; reasoning models' <think> blocks are removed.
 *
 * HTTP is done by running curl with argv (no shell).  The API key is written to
 * a mode-0600 header file passed with -H @file, so it never appears in the
 * process list.  No JSON library is needed: requests are built with json_str and
 * the one field we need is extracted with json_get_string.
 *
 * Playback runs the first available player (mpg123, ffplay, mpv, play, paplay,
 * aplay, afplay) in its own process group, which the presenter pauses with
 * SIGSTOP/SIGCONT - a player-independent pause button.  speak_async() forks a
 * "speaker" child that synthesises and then plays, so the UI never blocks on a
 * slow TTS engine.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "tts.h"
#include "config.h"

#include <ctype.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------ settings */

/**
 * Name:        api_key
 *
 * @brief       Read an API key from the environment variable named by a setting.
 *
 * Description: Keys are never stored in the config file itself; the config only names the
 *              variable (api_key_env, llm_key_env).
 *
 * Inputs:
 * @param[in]     envkey     setting holding the variable name.
 *
 * Outputs:
 * @return       The key, or "".
 */
static const char *api_key(const char *envkey)
{
    const char *name = cfg(envkey);
    const char *k = *name ? getenv(name) : NULL;
    return k ? k : "";
}

/**
 * Name:        tts_engine
 *
 * @brief       The TTS engine that will actually be used.
 *
 * Description: Resolves "auto" as described in the file overview.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Engine name: espeak, piper, api, cmd or none.
 */
const char *tts_engine(void)
{
    const char *e = cfg("tts_engine");
    if (strcmp(e, "auto") != 0)
        return e;
    if (*api_key("api_key_env"))
        return "api";
    char *model = expand_home(cfg("piper_model"));
    int piper = have_prog(cfg("piper_bin")) && file_exists(model);
    free(model);
    if (piper)
        return "piper";
    if (have_prog(cfg("espeak_bin")) || have_prog("espeak"))
        return "espeak";
    if (*cfg("tts_cmd"))
        return "cmd";
    return "none";
}

/**
 * Name:        tts_describe
 *
 * @brief       Human-readable description of the voice in use.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       New heap string, e.g. "piper (en_US-lessac-medium.onnx)".
 */
char *tts_describe(void)
{
    const char *e = tts_engine();
    if (!strcmp(e, "espeak"))
        return xasprintf("espeak (%s, %s wpm)", cfg("espeak_voice"), cfg("espeak_speed"));
    if (!strcmp(e, "piper"))
        return xasprintf("piper (%s)", path_basename(cfg("piper_model")));
    if (!strcmp(e, "api"))
        return xasprintf("api %s, %s/%s", cfg("api_base"), cfg("api_model"), cfg("api_voice"));
    if (!strcmp(e, "cmd"))
        return xasprintf("cmd: %s", cfg("tts_cmd"));
    return xstrdup("none (install espeak-ng or piper, or set tts_engine = api)");
}

/**
 * Name:        tts_settings_hash
 *
 * @brief       Hash of everything that affects how speech sounds.
 *
 * Description: Mixed into the per-slide cache key so changing voice, speed or model makes
 *              `build` regenerate audio, while unchanged slides are skipped.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       64-bit hash.
 */
uint64_t tts_settings_hash(void)
{
    static const char *keys[] = {
        "espeak_voice", "espeak_speed", "piper_model",      "tts_cmd",       "api_base",
        "api_model",    "api_voice",    "api_instructions", "audio_bitrate", NULL};
    uint64_t h = FNV_INIT;
    const char *e = tts_engine();
    h = fnv1a(e, strlen(e), h);
    for (int i = 0; keys[i]; i++)
    {
        const char *v = cfg(keys[i]);
        h = fnv1a(v, strlen(v) + 1, h);
    }
    return h;
}

/**
 * Name:        audio_ext
 *
 * @brief       File extension for generated narration.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       "mp3", "opus", "ogg" or "wav".
 */
const char *audio_ext(void)
{
    const char *f = cfg("audio_format");
    if (!strcmp(f, "opus") || !strcmp(f, "ogg") || !strcmp(f, "wav"))
        return f;
    return "mp3";
}

/* ------------------------------------------------------------------ helpers */

/**
 * Name:        write_temp_text
 *
 * @brief       Write text to a new temporary file.
 *
 * Inputs:
 * @param[in]     text       contents.
 * @param[in]     suffix     extension for the temp name.
 *
 * Outputs:
 * @return       New heap path, or NULL on failure.
 */
static char *write_temp_text(const char *text, const char *suffix)
{
    char *p = make_temp(suffix);
    if (write_file(p, text, strlen(text)) != 0)
    {
        free(p);
        return NULL;
    }
    return p;
}

/**
 * Name:        encode_audio
 *
 * @brief       Convert an audio file to the format implied by the output extension.
 *
 * Description: Prefers ffmpeg (mono, configured bitrate; libmp3lame or libopus in VoIP mode,
 *              tuned for speech).  Falls back to lame for MP3 and opusenc for Opus.  The input
 *              is deleted on success.
 *
 * Inputs:
 * @param[in]     in         source audio (usually WAV).
 * @param[in]     out        destination path; its extension selects the format.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message.
 * @return       0 on success, -1 on failure.
 */
static int encode_audio(const char *in, const char *out, char *err, size_t errlen)
{
    const char *ext = path_ext(out);
    const char *br = cfg("audio_bitrate");
    if (!strcasecmp(ext, path_ext(in)))
    {
        if (rename(in, out) == 0)
            return 0;
    }
    if (have_prog("ffmpeg"))
    {
        int r;
        if (!strcasecmp(ext, ".mp3"))
        {
            char *argv[] = {"ffmpeg", "-y",   "-v",         "error", "-i",       (char *)in,  "-ac",
                            "1",      "-c:a", "libmp3lame", "-b:a",  (char *)br, (char *)out, NULL};
            r = run_argv(argv, NULL, NULL);
        }
        else if (!strcasecmp(ext, ".opus") || !strcasecmp(ext, ".ogg"))
        {
            char *argv[] = {"ffmpeg",       "-y",   "-v",        "error",   "-i",   (char *)in,
                            "-ac",          "1",    "-c:a",      "libopus", "-b:a", (char *)br,
                            "-application", "voip", (char *)out, NULL};
            r = run_argv(argv, NULL, NULL);
        }
        else
        {
            char *argv[] = {"ffmpeg", "-y", "-v", "error", "-i", (char *)in, (char *)out, NULL};
            r = run_argv(argv, NULL, NULL);
        }
        if (r == 0)
        {
            unlink(in);
            return 0;
        }
        snprintf(err, errlen, "ffmpeg failed to encode %s (see %s)", ext, log_path());
        return -1;
    }
    if (!strcasecmp(ext, ".mp3") && have_prog("lame"))
    {
        char kb[16];
        snprintf(kb, sizeof kb, "%d", atoi(br) > 0 ? atoi(br) : 48);
        char *argv[] = {"lame", "--quiet", "-m", "m", "-b", kb, (char *)in, (char *)out, NULL};
        if (run_argv(argv, NULL, NULL) == 0)
        {
            unlink(in);
            return 0;
        }
    }
    if ((!strcasecmp(ext, ".opus") || !strcasecmp(ext, ".ogg")) && have_prog("opusenc"))
    {
        char kb[16];
        snprintf(kb, sizeof kb, "%d", atoi(br) > 0 ? atoi(br) : 24);
        char *argv[] = {"opusenc", "--quiet", "--bitrate", kb, (char *)in, (char *)out, NULL};
        if (run_argv(argv, NULL, NULL) == 0)
        {
            unlink(in);
            return 0;
        }
    }
    snprintf(err, errlen, "need ffmpeg (or lame/opusenc) to make %s; or set audio_format = wav",
             ext);
    return -1;
}

/**
 * Name:        http_post_json
 *
 * @brief       POST a JSON body with curl and save the response.
 *
 * Inputs:
 * @param[in]     url        endpoint.
 * @param[in]     key        bearer token, or "" for none (local servers).
 * @param[in]     json       request body.
 * @param[in]     out_path   file to receive the response body.
 *
 * Outputs:
 * @return       HTTP status code, or -1 if curl could not run or connect.
 */
static int http_post_json(const char *url, const char *key, const char *json, const char *out_path)
{
    if (!have_prog("curl"))
        return -1;
    char *body = write_temp_text(json, ".json");
    /*
     * Headers go through a private file read by curl (-H @file) so the
     * bearer token never appears on a command line visible in `ps`.
     */
    char *hdr = make_temp(".hdr");
    Str h;
    str_init(&h);
    str_add(&h, "Content-Type: application/json\n");
    if (key && *key)
        str_addf(&h, "Authorization: Bearer %s\n", key);
    FILE *fp = fopen(hdr, "w");
    if (fp)
    {
        chmod(hdr, 0600);
        fputs(h.s, fp);
        fclose(fp);
    }
    str_free(&h);
    char *hdrarg = xasprintf("@%s", hdr), *bodyarg = xasprintf("@%s", body);
    char *codefile = make_temp(".code");
    char *argv[] = {"curl", "-sS",          "--max-time",    "600",   "-X", "POST",
                    "-H",   hdrarg,         "--data-binary", bodyarg, "-o", (char *)out_path,
                    "-w",   "%{http_code}", (char *)url,     NULL};
    int r = run_argv(argv, NULL, codefile);
    int code = -1;
    char *c = read_file(codefile, NULL);
    if (c)
    {
        code = atoi(c);
        free(c);
    }
    if (r != 0 && code <= 0)
        code = -1;
    unlink(body);
    unlink(hdr);
    unlink(codefile);
    free(body);
    free(hdr);
    free(codefile);
    free(hdrarg);
    free(bodyarg);
    return code;
}

/**
 * Name:        http_error
 *
 * @brief       Build an error message from a failed HTTP response.
 *
 * Description: Tries the OpenAI-style "message" field, then FastAPI's "detail", then the raw
 *              body.
 *
 * Inputs:
 * @param[in]     what       short description of the request.
 * @param[in]     code       HTTP status (-1 for connection failure).
 * @param[in]     resp_path  file with the response body.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives the message.
 * @return       Nothing.
 */
static void http_error(const char *what, int code, const char *resp_path, char *err, size_t errlen)
{
    char *resp = read_file(resp_path, NULL);
    char *msg = resp ? json_get_string(resp, "message") : NULL;
    if (!msg && resp)
        msg = json_get_string(resp, "detail");
    if (code < 0)
        snprintf(err, errlen, "%s: request failed (is curl installed / server reachable?)", what);
    else
        snprintf(err, errlen, "%s: HTTP %d %.200s", what, code, msg ? msg : (resp ? resp : ""));
    free(msg);
    free(resp);
}

/**
 * Name:        chunk_text
 *
 * @brief       Split text into pieces of at most max characters.
 *
 * Description: Prefers to cut after ". ", "! ", "? " or a newline in the last two thirds of the
 *              window, then at a space, then hard.
 *
 * Inputs:
 * @param[in]     text       text to split.
 * @param[in]     max        maximum characters per piece.
 * @param[in,out] out        receives the pieces.
 *
 * Outputs:
 *                out        (updated in place, see Inputs)
 * @return       Nothing.
 */
static void chunk_text(const char *text, size_t max, StrList *out)
{
    size_t len = strlen(text), pos = 0;
    while (pos < len)
    {
        while (pos < len && isspace((unsigned char)text[pos]))
            pos++;
        if (pos >= len)
            break;
        size_t end = pos + max;
        if (end >= len)
        {
            sl_push(out, xstrdup(text + pos));
            break;
        }
        size_t cut = 0;
        for (size_t i = end; i > pos + max / 3; i--)
            if ((text[i] == '.' || text[i] == '!' || text[i] == '?' || text[i] == '\n') &&
                (isspace((unsigned char)text[i + 1])))
            {
                cut = i + 1;
                break;
            }
        if (!cut)
            for (size_t i = end; i > pos; i--)
                if (text[i] == ' ')
                {
                    cut = i;
                    break;
                }
        if (!cut)
            cut = end;
        sl_push(out, xstrndup(text + pos, cut - pos));
        pos = cut;
    }
}

/**
 * Name:        api_speech_one
 *
 * @brief       Synthesise one piece of text with the speech API.
 *
 * Inputs:
 * @param[in]     text       text (within the server's length limit).
 * @param[in]     out        file to receive the audio.
 * @param[in]     fmt        response_format: "mp3", "opus" or "wav".
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message.
 * @return       0 on success, -1 on failure.
 */
static int api_speech_one(const char *text, const char *out, const char *fmt, char *err,
                          size_t errlen)
{
    Str j;
    str_init(&j);
    str_add(&j, "{\"model\":");
    json_str(&j, cfg("api_model"));
    str_add(&j, ",\"voice\":");
    json_str(&j, cfg("api_voice"));
    str_add(&j, ",\"input\":");
    json_str(&j, text);
    str_add(&j, ",\"response_format\":");
    json_str(&j, fmt);
    if (*cfg("api_instructions"))
    {
        str_add(&j, ",\"instructions\":");
        json_str(&j, cfg("api_instructions"));
    }
    str_add(&j, "}");
    char *url = xasprintf("%s/audio/speech", cfg("api_base"));
    int code = http_post_json(url, api_key("api_key_env"), j.s, out);
    free(url);
    str_free(&j);
    if (code != 200)
    {
        http_error("speech API", code, out, err, errlen);
        unlink(out);
        return -1;
    }
    if (file_size(out) < 200)
    {
        http_error("speech API returned no audio", code, out, err, errlen);
        return -1;
    }
    return 0;
}

/**
 * Name:        concat_audio
 *
 * @brief       Join audio pieces into one file.
 *
 * Inputs:
 * @param[in]     parts      files in playback order.
 * @param[in]     out        destination.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message.
 * @return       0 on success, -1 on failure.
 */
static int concat_audio(StrList *parts, const char *out, char *err, size_t errlen)
{
    if (parts->n == 1)
    {
        if (rename(parts->v[0], out) == 0)
            return 0;
    }
    if (have_prog("ffmpeg"))
    {
        char *list = make_temp(".txt");
        FILE *fp = fopen(list, "w");
        for (int i = 0; fp && i < parts->n; i++)
            fprintf(fp, "file '%s'\n", parts->v[i]);
        if (fp)
            fclose(fp);
        char *argv[] = {"ffmpeg", "-y", "-v", "error", "-f",   "concat",    "-safe",
                        "0",      "-i", list, "-c",    "copy", (char *)out, NULL};
        int r = run_argv(argv, NULL, NULL);
        unlink(list);
        free(list);
        if (r == 0)
            return 0;
    }
    if (ends_with_ci(out, ".mp3"))
    { /* MP3 frames concatenate fine */
        FILE *o = fopen(out, "wb");
        if (!o)
        {
            snprintf(err, errlen, "cannot write %s", out);
            return -1;
        }
        for (int i = 0; i < parts->n; i++)
        {
            size_t n;
            char *d = read_file(parts->v[i], &n);
            if (d)
            {
                fwrite(d, 1, n, o);
                free(d);
            }
        }
        fclose(o);
        return 0;
    }
    snprintf(err, errlen, "need ffmpeg to join long audio");
    return -1;
}

/**
 * Name:        synth_api
 *
 * @brief       Synthesise arbitrarily long text with the speech API.
 *
 * Inputs:
 * @param[in]     text       text to speak.
 * @param[in]     out        destination audio file.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message.
 * @return       0 on success, -1 on failure.
 */
static int synth_api(const char *text, const char *out, char *err, size_t errlen)
{
    const char *ext = path_ext(out);
    const char *fmt = !strcasecmp(ext, ".wav")                                  ? "wav"
                      : (!strcasecmp(ext, ".opus") || !strcasecmp(ext, ".ogg")) ? "opus"
                                                                                : "mp3";
    int max = cfg_int("api_chunk");
    if (max < 200)
        max = 3000;
    StrList chunks = {0}, parts = {0};
    chunk_text(text, (size_t)max, &chunks);
    int r = 0;
    for (int i = 0; i < chunks.n && r == 0; i++)
    {
        char *suffix = xasprintf(".%s", fmt);
        char *part = make_temp(suffix);
        free(suffix);
        r = api_speech_one(chunks.v[i], part, fmt, err, errlen);
        sl_push(&parts, part);
    }
    if (r == 0)
        r = concat_audio(&parts, out, err, errlen);
    for (int i = 0; i < parts.n; i++)
        unlink(parts.v[i]);
    sl_free(&parts);
    sl_free(&chunks);
    return r;
}

/**
 * Name:        fill_template
 *
 * @brief       Substitute {in}, {out} and {file} in a user command template.
 *
 * Description: Every substituted value is shell-quoted, so file names with spaces or quotes are
 *              safe.
 *
 * Inputs:
 * @param[in]     tpl        template.
 * @param[in]     in         value for {in} (may be NULL).
 * @param[in]     out        value for {out} (may be NULL).
 * @param[in]     file       value for {file} (may be NULL).
 *
 * Outputs:
 * @return       New heap command line.
 */
static char *fill_template(const char *tpl, const char *in, const char *out, const char *file)
{
    Str b;
    str_init(&b);
    for (const char *p = tpl; *p;)
    {
        const char *rep = NULL;
        size_t skip = 0;
        if (starts_with(p, "{in}"))
        {
            rep = in;
            skip = 4;
        }
        else if (starts_with(p, "{out}"))
        {
            rep = out;
            skip = 5;
        }
        else if (starts_with(p, "{file}"))
        {
            rep = file;
            skip = 6;
        }
        if (rep)
        {
            char *q = shell_quote(rep);
            str_add(&b, q);
            free(q);
            p += skip;
        }
        else
            str_addc(&b, *p++);
    }
    return str_take(&b);
}

/* ------------------------------------------------------------------ synth */

/**
 * Name:        tts_synth
 *
 * @brief       Synthesise text to an audio file with the configured engine.
 *
 * Description: Blocking.  Local engines write a WAV which is then encoded to the target format;
 *              the API engine requests the format directly.
 *
 * Inputs:
 * @param[in]     text       text to speak.
 * @param[in]     out        destination; the extension selects mp3/opus/ogg/wav.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message.
 * @return       0 on success, -1 on failure.
 */
int tts_synth(const char *text, const char *out, char *err, size_t errlen)
{
    const char *eng = tts_engine();
    log_msg("tts %s -> %s (%zu chars)", eng, out, strlen(text));
    if (!strcmp(eng, "api"))
        return synth_api(text, out, err, errlen);

    char *in = write_temp_text(text, ".txt");
    char *wav = make_temp(".wav");
    int r = -1;
    if (!strcmp(eng, "espeak"))
    {
        const char *bin = have_prog(cfg("espeak_bin")) ? cfg("espeak_bin") : "espeak";
        char *argv[] = {(char *)bin,
                        "-v",
                        (char *)cfg("espeak_voice"),
                        "-s",
                        (char *)cfg("espeak_speed"),
                        "-f",
                        in,
                        "-w",
                        wav,
                        NULL};
        r = run_argv(argv, NULL, NULL);
        if (r)
            snprintf(err, errlen, "%s failed (see %s)", bin, log_path());
    }
    else if (!strcmp(eng, "piper"))
    {
        char *model = expand_home(cfg("piper_model"));
        char *argv[] = {(char *)cfg("piper_bin"), "--model", model, "--output_file", wav, NULL};
        r = run_argv(argv, in, NULL);
        if (r)
            snprintf(err, errlen, "piper failed (model %s; see %s)", model, log_path());
        free(model);
    }
    else if (!strcmp(eng, "cmd"))
    {
        char *cmd = fill_template(cfg("tts_cmd"), in, wav, wav);
        r = run_sh(cmd);
        free(cmd);
        if (r)
            snprintf(err, errlen, "tts_cmd failed (see %s)", log_path());
    }
    else
    {
        snprintf(err, errlen, "no TTS engine: install espeak-ng or piper, or configure tts_engine");
    }
    if (r == 0 && file_size(wav) <= 44)
    {
        r = -1;
        snprintf(err, errlen, "TTS produced no audio");
    }
    if (r == 0)
        r = encode_audio(wav, out, err, errlen);
    unlink(in);
    unlink(wav);
    free(in);
    free(wav);
    return r;
}

/* ------------------------------------------------------------------ LLM */

/**
 * Name:        llm_chat
 *
 * @brief       Ask the configured chat model a question.
 *
 * Inputs:
 * @param[in]     system     system prompt.
 * @param[in]     user       user message.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message on failure.
 * @return       New heap string with the reply (trimmed, <think> blocks removed), or NULL.
 */
char *llm_chat(const char *system, const char *user, char *err, size_t errlen)
{
    Str j;
    str_init(&j);
    str_add(&j, "{\"model\":");
    json_str(&j, cfg("llm_model"));
    str_addf(
        &j,
        ",\"temperature\":%.2f,\"max_tokens\":1200,\"messages\":[{\"role\":\"system\",\"content\":",
        cfg_double("llm_temperature"));
    json_str(&j, system);
    str_add(&j, "},{\"role\":\"user\",\"content\":");
    json_str(&j, user);
    str_add(&j, "}]}");
    char *url = xasprintf("%s/chat/completions", cfg("llm_base"));
    char *resp_path = make_temp(".json");
    int code = http_post_json(url, api_key("llm_key_env"), j.s, resp_path);
    str_free(&j);
    free(url);
    char *out = NULL;
    if (code == 200)
    {
        char *resp = read_file(resp_path, NULL);
        out = resp ? json_get_string(resp, "content") : NULL;
        if (!out)
            snprintf(err, errlen, "LLM reply had no content");
        free(resp);
    }
    else
    {
        http_error("LLM", code, resp_path, err, errlen);
    }
    unlink(resp_path);
    free(resp_path);
    if (out)
    {
        /* drop <think>...</think> blocks of reasoning models */
        char *th;
        while ((th = strstr(out, "<think>")) != NULL)
        {
            char *e = strstr(th, "</think>");
            if (!e)
            {
                *th = 0;
                break;
            }
            memmove(th, e + 8, strlen(e + 8) + 1);
        }
        char *t = xstrdup(trim(out));
        free(out);
        out = t;
    }
    return out;
}

/* ------------------------------------------------------------------ playback */

/**
 * Name:        player_argv
 *
 * @brief       Choose an audio player and build its command line.
 *
 * Description: Players that cannot handle the file type are skipped (mpg123 only plays MP3,
 *              aplay/paplay only WAV).
 *
 * Inputs:
 * @param[in]     file       audio file.
 * @param[in]     store      reserved, unused.
 * @param[in]     storelen   reserved, unused.
 *
 * Outputs:
 * @param[out]    argv       receives a NULL-terminated vector (at least 12 slots).
 * @return       0 if a player was found, -1 otherwise.
 */
static int player_argv(const char *file, char **argv, char *store, size_t storelen)
{
    (void)store;
    (void)storelen;
    const char *pl = cfg("player");
    int wav = ends_with_ci(file, ".wav"), mp3 = ends_with_ci(file, ".mp3");
    const char *order[] = {"mpg123", "ffplay", "mpv", "play", "paplay", "aplay", "afplay", NULL};
    for (int i = 0; order[i]; i++)
    {
        const char *p = order[i];
        if (strcmp(pl, "auto") != 0 && strcmp(pl, p) != 0)
            continue;
        if (!have_prog(p))
            continue;
        if (!strcmp(p, "mpg123") && !mp3)
            continue;
        if ((!strcmp(p, "paplay") || !strcmp(p, "aplay")) && !wav)
            continue;
        int n = 0;
        argv[n++] = (char *)p;
        if (!strcmp(p, "mpg123"))
            argv[n++] = "-q";
        else if (!strcmp(p, "ffplay"))
        {
            argv[n++] = "-nodisp";
            argv[n++] = "-autoexit";
            argv[n++] = "-loglevel";
            argv[n++] = "quiet";
        }
        else if (!strcmp(p, "mpv"))
        {
            argv[n++] = "--no-video";
            argv[n++] = "--really-quiet";
        }
        else if (!strcmp(p, "play"))
            argv[n++] = "-q";
        argv[n++] = (char *)file;
        argv[n] = NULL;
        return 0;
    }
    return -1;
}

/**
 * Name:        player_describe
 *
 * @brief       Describe the configured or available audio players.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       New heap string.
 */
char *player_describe(void)
{
    const char *pl = cfg("player");
    if (strcmp(pl, "auto") != 0)
        return xstrdup(pl);
    const char *order[] = {"mpg123", "ffplay", "mpv", "play", "paplay", "aplay", "afplay", NULL};
    Str s;
    str_init(&s);
    for (int i = 0; order[i]; i++)
        if (have_prog(order[i]))
        {
            if (s.len)
                str_add(&s, ", ");
            str_add(&s, order[i]);
        }
    if (!s.len)
        str_add(&s, "none found (install mpg123, ffmpeg or mpv)");
    return str_take(&s);
}

/**
 * Name:        audio_play
 *
 * @brief       Start playing an audio file in the background.
 *
 * Description: A player setting containing {file} or a space is treated as a shell command
 *              template.
 *
 * Inputs:
 * @param[in]     file       audio file.
 *
 * Outputs:
 * @return       Player pid (a process-group leader), or -1.
 */
pid_t audio_play(const char *file)
{
    const char *pl = cfg("player");
    if (strstr(pl, "{file}") || strchr(pl, ' '))
    { /* user command template */
        char *cmd;
        if (strstr(pl, "{file}"))
            cmd = fill_template(pl, NULL, NULL, file);
        else
        {
            char *q = shell_quote(file);
            cmd = xasprintf("%s %s", pl, q);
            free(q);
        }
        char *argv[] = {"/bin/sh", "-c", cmd, NULL};
        pid_t p = spawn_bg(argv);
        free(cmd);
        return p;
    }
    char *argv[12];
    if (player_argv(file, argv, NULL, 0) != 0)
        return -1;
    return spawn_bg(argv);
}

/**
 * Name:        audio_play_wait
 *
 * @brief       Play an audio file and wait until it finishes.
 *
 * Inputs:
 * @param[in]     file       audio file.
 *
 * Outputs:
 * @return       0 when done, -1 if no player could start.
 */
int audio_play_wait(const char *file)
{
    pid_t p = audio_play(file);
    if (p <= 0)
        return -1;
    while (proc_alive(p))
        usleep(100000);
    return 0;
}

/**
 * Name:        speak_async
 *
 * @brief       Speak text in the background.
 *
 * Description: Forks a speaker child in its own process group.  espeak speaks directly; other
 *              engines synthesise to a temp file and then play it, all inside the child, so
 *              proc_pause/proc_kill on the returned pid control the whole pipeline.
 *
 * Inputs:
 * @param[in]     text       text to speak.
 *
 * Outputs:
 * @return       Speaker pid, or -1 if no engine is available.
 */
pid_t speak_async(const char *text)
{
    const char *eng = tts_engine();
    if (!strcmp(eng, "none"))
        return -1;
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid > 0)
        return pid;
    /* child: own process group so the whole pipeline can be stopped / paused */
    /*
     * Child: become a process-group leader so the whole pipeline (TTS
     * engine, encoder, player) can be paused or stopped with one signal.
     */
    setsid();
    signal(SIGINT, SIG_DFL);
    g_quiet_children = 1;
    g_keep_group = 1; /* the player must stay in this process group */
    if (!strcmp(eng, "espeak"))
    {
        char *in = write_temp_text(text, ".txt");
        const char *bin = have_prog(cfg("espeak_bin")) ? cfg("espeak_bin") : "espeak";
        char *argv[] = {
            (char *)bin, "-v", (char *)cfg("espeak_voice"), "-s", (char *)cfg("espeak_speed"), "-f",
            in,          NULL};
        run_argv(argv, NULL, NULL);
        unlink(in);
        _exit(0);
    }
    char *suffix = xasprintf(".%s", !strcmp(eng, "api") ? "mp3" : "wav");
    char *out = make_temp(suffix);
    char err[256];
    /* wav needs no encoder for local engines */
    if (tts_synth(text, out, err, sizeof err) == 0)
    {
        audio_play_wait(out);
    }
    else
    {
        log_msg("speak: %s", err);
    }
    unlink(out);
    _exit(0);
}
