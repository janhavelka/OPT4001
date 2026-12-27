/**
 * @file BuildConfig.h
 * @brief Build-time configuration for examples.
 *
 * Define LOG_LEVEL via build_flags in platformio.ini, or accept defaults here.
 */

#pragma once

/// @brief Level 0 disables logging, 1 enables errors, and 2 through 4 add warnings and info.
#ifndef LOG_LEVEL
#define LOG_LEVEL 2
#endif
