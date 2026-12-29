#pragma once

void SetupLog(bool enableLogging, int logLevel);

// The file is buffered: without this, a crash or a freeze loses the last lines.
void FlushLog();
