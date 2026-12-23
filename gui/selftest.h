// vvg's headless self-tests (selftest.cpp). Both return the exit code.
#pragma once

#include "mainwindow.h"

// VVG_SELFTEST=1: the column width plan, the copied command line and the
// model on the first of `paths`: size, sort, copy, filter, find.
int runModelSelfTest(const QStringList& paths);
// VVG_WINTEST=1: the window with `paths` open and `view` applied, then every
// check a VVG_* variable names.
int runWindowSelfTest(const QStringList& paths, const MainWindow::ViewOptions& view);
