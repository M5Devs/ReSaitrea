# JNI entry points are looked up by name from C++.
-keepclasseswithmembernames class com.m5dev.resaitrea.live.HubNative { native <methods>; }
-keep class com.m5dev.resaitrea.live.HubNative { *; }
# Native code calls back into these.
-keep class com.m5dev.resaitrea.capture.CodecBufferReleaser { *; }
