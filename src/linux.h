#pragma once
/* slop-linux: run static Linux i386 programs */
void linux_init(void);
int linux_run(const char *abs, int argc, char **argv);   /* returns an exit code like a shell would */
int linux_is_elf(const char *abs);
int linux_is_applet(const char *name);
int shell_run_slop(const char *abs, int argc, char **argv);
