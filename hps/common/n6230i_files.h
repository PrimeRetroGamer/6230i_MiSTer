// SPDX-License-Identifier: GPL-3.0-or-later
// The files through which MiSTer_6230i (hps/main) and n6230ictl work together.
#ifndef N6230I_FILES_H
#define N6230I_FILES_H

#define F_CTL       "/media/fat/games/6230i/bin/n6230ictl"
#define F_LOG       "/tmp/n6230iwatch.log"
#define F_LOCKFILE  "/tmp/n6230ictl.lock"        // locked while the controller runs
#define F_PID       "/tmp/n6230ictl.pid"
#define F_INSTALL   "/tmp/n6230iinstall"        // the path of a Java program to install, from Main
#define F_INFO      "/tmp/n6230iinfo"           // a message for the screen, from the controller
#define F_FINAL     "/tmp/n6230ifinal"           // how the last save went: saved, none, failed or lost

#endif
