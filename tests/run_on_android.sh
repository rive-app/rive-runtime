set -e

BINARY_PATH="$1"
BINARY_NAME="$(basename $BINARY_PATH)"
shift

./push_console_app_to_android.sh $BINARY_PATH
# adb shell hands the phone none of our environment.
adb shell "cd /data/local/tmp; RIVE_ORE_REQUIRE_BACKENDS=$RIVE_ORE_REQUIRE_BACKENDS ./$BINARY_NAME $@"
