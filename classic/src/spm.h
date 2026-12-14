#pragma once
int spm_main(int argc, char **argv);
typedef struct { char name[32], version[16], type[8], desc[96], depends[128]; int installed; } spm_pkg;
int spm_list_ports(spm_pkg *out, int max);
