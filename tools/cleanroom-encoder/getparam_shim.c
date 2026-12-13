// Plan B step 8.3(1): supply the 5th ABI symbol required by
// codec-l2hc/src/main/cpp/l2hc_vendor.cpp::try_open() (dlsym of
// AudioL2hcEncGetParam). The clean-room L2HC-native-linux v1.1.1 exposes only
// GetSize/Init/SetParam/Apply (include/l2hc_native.h:35-38).
//
// Returning nonzero is intentional: the project already has a fallback for
// that case (l2hc_vendor.cpp:94 -> memset current; :128 -> params = current,
// then overwrite rate/bits/channels/frame/bitrate). No project code changes.
//
// Encoded output must be verified unchanged with /data/local/tmp/bitmatch.

int AudioL2hcEncGetParam(void *encoder, void *param) {
    (void)encoder;
    (void)param;
    return -1;
}
