#pragma once
#define SLOPOS_VERSION "v0.5"
void shell_banner(void);
void shell_exec(char *line);
int shell_main(int argc, char **argv);
int shell_run_slop(const char *abs, int argc, char **argv);
extern int shell_busy;
void system_poweroff(void);
