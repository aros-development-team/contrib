/*
 * Copyright (c) 2026 Michele Dipace <michele.dipace@kaffeine.net>
 * SPDX-License-Identifier: MIT
 *
 * support.h - what the two preferences editors show under Project. It is
 * only ever opened from the menu: nothing here is shown at start or at
 * any other time.
 */

#ifndef EDGESNAP_SUPPORT_H
#define EDGESNAP_SUPPORT_H

#define ESP_REPO_URL    "https://github.com/kaffeine1/edgesnap"

/* The About text: version, date, author, licence and the repository. */
const char *esp_about_body(void);

#endif /* EDGESNAP_SUPPORT_H */
