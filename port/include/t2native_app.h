#ifndef T2NATIVE_APP_H
#define T2NATIVE_APP_H
#ifdef __cplusplus
extern "C" {
#endif
int  T2NativeApp_Init(int width, int height);
void T2NativeApp_FrameStart(void);
void T2NativeApp_FrameDraw(void);
void T2NativeApp_FrameEnd(const char *shot_path);
#define T2_STAGE_LEAD 8              /* VI frames to stage before the first one presented: a game frame spans up to 4 */
void T2NativeApp_StageEnable(int on);   /* off: the coming frames are not presented, stage nothing */
void T2NativeApp_FrameSkip(void);   /* a game frame that is not presented: drop its staged draws */
void T2NativeApp_Shutdown(void);
void T2NativeApp_ReleaseGL(void);
#ifdef __cplusplus
}
#endif
#endif
