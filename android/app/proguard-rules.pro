# JNI entry points are looked up by name from C++.
-keepclasseswithmembernames class dev.resaitrea.app.live.HubNative { native <methods>; }
-keep class dev.resaitrea.app.live.HubNative { *; }
# Native code calls back into these.
-keep class dev.resaitrea.app.capture.CodecBufferReleaser { *; }
