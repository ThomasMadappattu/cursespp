/**
 * @file    config.h
 *
 * key = value settings
 * Order: built-in defaults < ~/.config/cursespp/config < ./cursespp.conf
 *        < environment CURSESPP_<KEY> < per-lecture "% set key = value"
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_CONFIG_H
#define CPP_CONFIG_H
#include <stdio.h>

void cfg_load(void);
const char *cfg(const char *key); /**< never NULL ("" if unset) */
int cfg_int(const char *key);
double cfg_double(const char *key);
int cfg_bool(const char *key);
void cfg_set(const char *key, const char *val);
void cfg_write_default(FILE *fp);
const char *cfg_user_path(void);

#endif
