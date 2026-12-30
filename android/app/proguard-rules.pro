# Ember exchanges data with the native library through JNI and reflection.
# Keep the Java bridge classes and all of their members intact.
-keep class com.binaryinktn.ember.** { *; }

# Native methods are registered or looked up by name from C.
-keepclasseswithmembernames,includedescriptorclasses class * {
    native <methods>;
}

-keepattributes *Annotation*, Signature, InnerClasses, EnclosingMethod, SourceFile, LineNumberTable

# Keep standard Android entry points referenced only from the manifest.
-keep class * extends android.app.Activity { *; }
-keep class * extends android.app.Application { *; }
-keep class * extends android.app.Service { *; }
-keep class * extends android.content.BroadcastReceiver { *; }
-keep class * extends android.content.ContentProvider { *; }
