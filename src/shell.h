#pragma once
#define SLOPOS_VERSION "v0.3"
void shell_banner(void);
void shell_exec(char *line);
void shell_run(void);
extern int shell_busy;
void system_poweroff(void);
