#ifndef MX_ERR_H
#define MX_ERR_H
#include <stdarg.h>
void warn(const char *,...);
void warnx(const char *,...);
void vwarn(const char *,va_list);
void vwarnx(const char *,va_list);
void err(int,const char *,...) __attribute__((noreturn));
void errx(int,const char *,...) __attribute__((noreturn));
void verr(int,const char *,va_list) __attribute__((noreturn));
void verrx(int,const char *,va_list) __attribute__((noreturn));
const char *getprogname(void);
void setprogname(const char *);
#endif
