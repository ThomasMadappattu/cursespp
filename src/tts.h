/**
 * @file    tts.h
 *
 * speech synthesis, LLM narration and audio playback
 *
 * @verbatim
 * Engines (config key tts_engine):
 *   espeak  espeak-ng / espeak          (tiny, robotic, offline)
 *   piper   piper neural voices          (natural, offline, fast on CPU)
 *   api     any OpenAI-compatible /audio/speech server:
 *           Kokoro-FastAPI (local), OpenAI tts-1 / gpt-4o-mini-tts, DeepInfra ...
 *   cmd     your own command, e.g. "flite -f {in} -o {out}"
 * @endverbatim
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_TTS_H
#define CPP_TTS_H
#include "common.h"

const char *tts_engine(void);     /**< resolved engine ("none" if unavailable) */
char *tts_describe(void);         /**< "piper (en_US-lessac-medium)" etc. */
uint64_t tts_settings_hash(void); /**< changes when voice settings change */
const char *audio_ext(void);      /**< "mp3", "opus", "ogg" or "wav" */

/* synthesize text to an audio file (format from the file extension); blocking */
int tts_synth(const char *text, const char *out, char *err, size_t errlen);

/* ask the configured chat LLM; returns malloc'd reply or NULL (err filled) */
char *llm_chat(const char *system, const char *user, char *err, size_t errlen);

/* playback (background process group; use proc_kill / proc_pause / proc_alive) */
pid_t audio_play(const char *file);
int audio_play_wait(const char *file);
pid_t speak_async(const char *text); /**< synthesize + play in background */
char *player_describe(void);

#endif
