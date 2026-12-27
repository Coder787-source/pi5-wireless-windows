#pragma once
/* Request numbers as Linux encodes them, so the DRM headers compile unchanged. */
#ifndef _IOC
#define _IOC(d,t,n,s) (((unsigned long)(d)<<30)|((unsigned long)(s)<<16)|((unsigned long)(t)<<8)|(unsigned long)(n))
#endif
#define _IO(t,n) _IOC(0,t,n,0)
#define _IOW(t,n,type) _IOC(1,t,n,sizeof(type))
#define _IOR(t,n,type) _IOC(2,t,n,sizeof(type))
#define _IOWR(t,n,type) _IOC(3,t,n,sizeof(type))
