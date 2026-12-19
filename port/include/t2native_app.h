#ifndef T2NATIVE_APP_H
#define T2NATIVE_APP_H
#ifdef __cplusplus
extern "C" {
#endif
int  T2NativeApp_Init(int width, int height);
void T2NativeApp_FrameStart(void);
void T2NativeApp_FrameDraw(void);
void T2NativeApp_FrameEnd(const char *shot_path);
void T2NativeApp_Shutdown(void);
void T2NativeApp_ReleaseGL(void);
#ifdef __cplusplus
}
#endif
#endif
