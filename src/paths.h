#pragma once
/* Where things live. On SlopOS everything has its classic place (/usr/ports,
 * /usr/local/bin, /lib, /var/spm). Built with SLOP_HOST (the .deb for Linux
 * Mint / Cinnamon and other distros), the read-only data comes from
 * <prefix>/share/slopos and everything spm writes goes under the user's own
 * home (~/.local/bin, ~/.local/share/slopos), so nothing needs root. */

extern int slop_hosted;           /* 1 when running on someone else's distro */
extern const char *p_ports;       /* the ports tree */
extern const char *p_bin;         /* where spm installs programs */
extern const char *p_lib;         /* where spm installs SlopScript libraries */
extern const char *p_db;          /* spm's installed-package records */
extern const char *p_spm;         /* spm's own state: world, history, slopcache, news */
extern const char *p_conf;        /* spm's config: make.slop, package.use */
extern const char *p_myports;     /* `spm new` puts your own ports here */
extern const char *p_home;        /* the user's home */
extern const char *p_doc;         /* the SlopScript reference */
extern const char *p_self;        /* this binary (slopsh) */
extern const char *p_slopscript;  /* the interpreter, for #! lines */
extern const char *p_slopde;      /* the desktop */
extern const char *p_data;        /* shared read-only data (icons, wallpaper) */

extern int p_bin_on_path;         /* was p_bin on $PATH before we added it? */

void paths_init(void);
