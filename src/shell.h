#pragma once
#define SLOPOS_VERSION "v1.0"
#define SLOPOS_CODENAME "Cinnamon Roll"
void shell_banner(void);
void shell_exec(char *line);
int shell_main(int argc, char **argv);
int shell_run_slop(const char *abs, int argc, char **argv);
extern int shell_busy;
void system_poweroff(void);
