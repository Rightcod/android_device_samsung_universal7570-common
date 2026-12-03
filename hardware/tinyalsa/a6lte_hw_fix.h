#include <errno.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sound/asound.h>
#include <log/log.h>
typedef struct snd_pcm_hw_params a6hp_t;
#define A6FM SNDRV_PCM_HW_PARAM_FIRST_MASK
#define A6LM SNDRV_PCM_HW_PARAM_LAST_MASK
#define A6FI SNDRV_PCM_HW_PARAM_FIRST_INTERVAL
#define A6LI SNDRV_PCM_HW_PARAM_LAST_INTERVAL
#define A6P(x) SNDRV_PCM_HW_PARAM_##x
static inline void a6_in(a6hp_t *q){unsigned n;memset(q,0,sizeof(*q));for(n=A6FM;n<=A6LM;n++)memset(q->masks[n-A6FM].bits,0xff,sizeof(q->masks[0].bits));for(n=A6FI;n<=A6LI;n++)q->intervals[n-A6FI].max=~0U;q->rmask=~0U;q->info=~0U;}
static inline int a6_tm(int fd,a6hp_t *c,const a6hp_t *p,int k){a6hp_t t=*c;t.masks[k-A6FM]=p->masks[k-A6FM];t.rmask=~0U;if(!ioctl(fd,SNDRV_PCM_IOCTL_HW_REFINE,&t)){*c=t;return 1;}return 0;}
static inline int a6_tv(int fd,a6hp_t *c,int k,unsigned v){a6hp_t t=*c;struct snd_interval *iv=&t.intervals[k-A6FI];iv->min=iv->max=v;iv->openmin=iv->openmax=0;iv->integer=1;t.rmask=~0U;if(!ioctl(fd,SNDRV_PCM_IOCTL_HW_REFINE,&t)){*c=t;return 1;}return 0;}
static inline int a6_tn(int fd,a6hp_t *c,int k,unsigned v){a6hp_t t=*c;struct snd_interval *iv=&t.intervals[k-A6FI];if(v<iv->min)v=iv->min;if(v>iv->max)v=iv->max;iv->min=v;iv->openmin=0;t.rmask=~0U;if(!ioctl(fd,SNDRV_PCM_IOCTL_HW_REFINE,&t)){*c=t;return 1;}return 0;}
static int a6lte_hw_params_ioctl(int fd,a6hp_t *p){int r=ioctl(fd,SNDRV_PCM_IOCTL_HW_PARAMS,p);if(!r)return 0;int oe=errno;a6hp_t c;a6_in(&c);if(ioctl(fd,SNDRV_PCM_IOCTL_HW_REFINE,&c)){__android_log_print(ANDROID_LOG_ERROR,"libalsa7870","a6_fix ref err=%d orig=%d",errno,oe);errno=oe;return -1;}
unsigned ch=p->intervals[A6P(CHANNELS)-A6FI].min,rt=p->intervals[A6P(RATE)-A6FI].min,ps=p->intervals[A6P(PERIOD_SIZE)-A6FI].min,pc=p->intervals[A6P(PERIODS)-A6FI].min;
__android_log_print(ANDROID_LOG_INFO,"libalsa7870","a6_fix req f=%x a=%x ch=%u rt=%u ps=%u pc=%u fl=%x hw f=%x ch=%u-%u rt=%u-%u ps=%u-%u pc=%u-%u",p->masks[A6P(FORMAT)-A6FM].bits[0],p->masks[A6P(ACCESS)-A6FM].bits[0],ch,rt,ps,pc,p->flags,c.masks[A6P(FORMAT)-A6FM].bits[0],c.intervals[A6P(CHANNELS)-A6FI].min,c.intervals[A6P(CHANNELS)-A6FI].max,c.intervals[A6P(RATE)-A6FI].min,c.intervals[A6P(RATE)-A6FI].max,c.intervals[A6P(PERIOD_SIZE)-A6FI].min,c.intervals[A6P(PERIOD_SIZE)-A6FI].max,c.intervals[A6P(PERIODS)-A6FI].min,c.intervals[A6P(PERIODS)-A6FI].max);
a6_tm(fd,&c,p,A6P(ACCESS));a6_tm(fd,&c,p,A6P(FORMAT));a6_tm(fd,&c,p,A6P(SUBFORMAT));if(!a6_tv(fd,&c,A6P(CHANNELS),ch))a6_tv(fd,&c,A6P(CHANNELS),c.intervals[A6P(CHANNELS)-A6FI].min);if(!a6_tv(fd,&c,A6P(RATE),rt)){unsigned fb[3]={16000,48000,8000};for(int k=0;k<3;k++)if(a6_tv(fd,&c,A6P(RATE),fb[k]))break;}a6_tn(fd,&c,A6P(PERIOD_SIZE),ps);if(!a6_tv(fd,&c,A6P(PERIODS),pc))a6_tn(fd,&c,A6P(PERIODS),pc);
c.rmask=~0U;c.flags=p->flags;r=ioctl(fd,SNDRV_PCM_IOCTL_HW_PARAMS,&c);if(r&&c.flags){c.flags=0;c.rmask=~0U;r=ioctl(fd,SNDRV_PCM_IOCTL_HW_PARAMS,&c);}if(!r){*p=c;__android_log_print(ANDROID_LOG_INFO,"libalsa7870","a6_fix OK f=%x ch=%u rt=%u ps=%u pc=%u",c.masks[A6P(FORMAT)-A6FM].bits[0],c.intervals[A6P(CHANNELS)-A6FI].min,c.intervals[A6P(RATE)-A6FI].min,c.intervals[A6P(PERIOD_SIZE)-A6FI].min,c.intervals[A6P(PERIODS)-A6FI].min);return 0;}errno=oe;return -1;}
