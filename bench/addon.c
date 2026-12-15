#include <node_api.h>
#include <stdint.h>

#define CALL(expr)                                                             \
  do {                                                                         \
    if ((expr) != napi_ok) {                                                   \
      napi_throw_error(env, NULL, #expr);                                      \
      return NULL;                                                             \
    }                                                                          \
  } while (0)

static napi_value host(napi_env env, napi_callback_info info) {
  napi_value args[2], result;
  size_t count = 2;
  double a, b;
  CALL(napi_get_cb_info(env, info, &count, args, NULL, NULL));
  if (count != 2) {
    napi_throw_error(env, NULL, "expected two numbers");
    return NULL;
  }
  CALL(napi_get_value_double(env, args[0], &a));
  CALL(napi_get_value_double(env, args[1], &b));
  CALL(napi_create_double(env, a + b, &result));
  return result;
}

static napi_value loop(napi_env env, napi_callback_info info) {
  napi_value input[3], receiver, args[2], result;
  size_t argc = 3;
  int32_t count, sum = 0;
  int32_t mode;
  CALL(napi_get_cb_info(env, info, &argc, input, NULL, NULL));
  if (argc != 3) {
    napi_throw_error(env, NULL, "expected target, count and mode");
    return NULL;
  }
  CALL(napi_get_value_int32(env, input[1], &count));
  CALL(napi_get_value_int32(env, input[2], &mode));
  CALL(napi_get_undefined(env, &receiver));
  CALL(napi_create_double(env, 1, &args[1]));
  for (int i = 0; i < count; ++i) {
    napi_handle_scope scope;
    CALL(napi_open_handle_scope(env, &scope));
    napi_value fn = input[0];
    if (mode == 1)
      CALL(napi_get_named_property(env, input[0], "add", &fn));
    if (mode == 2) {
      CALL(napi_get_named_property(env, input[0], "answer", &result));
    } else {
      CALL(napi_create_double(env, i & 255, &args[0]));
      CALL(napi_call_function(env, receiver, fn, 2, args, &result));
    }
    int32_t x;
    CALL(napi_get_value_int32(env, result, &x));
    sum += x;
    CALL(napi_close_handle_scope(env, scope));
  }
  CALL(napi_create_int32(env, sum, &result));
  return result;
}

static napi_value host_sum(napi_env env, napi_callback_info info) {
  napi_value view, result;
  size_t argc = 1, length;
  napi_typedarray_type type;
  void *data;
  CALL(napi_get_cb_info(env, info, &argc, &view, NULL, NULL));
  if (!argc) {
    napi_throw_error(env, NULL, "expected bytes");
    return NULL;
  }
  CALL(napi_get_typedarray_info(env, view, &type, &length, &data, NULL, NULL));
  if (type != napi_uint8_array) {
    napi_throw_error(env, NULL, "expected Uint8Array");
    return NULL;
  }
  const uint8_t *bytes = data;
  uint32_t sum = 0;
  for (size_t i = 0; i < length; ++i)
    sum += bytes[i] + 1;
  CALL(napi_create_uint32(env, sum, &result));
  return result;
}

NAPI_MODULE_INIT() {
  napi_value f;
  CALL(napi_create_function(env, "hostSum", NAPI_AUTO_LENGTH, host_sum, NULL,
                            &f));
  CALL(napi_set_named_property(env, exports, "hostSum", f));
  CALL(napi_create_function(env, "host", NAPI_AUTO_LENGTH, host, NULL, &f));
  CALL(napi_set_named_property(env, exports, "host", f));
  CALL(napi_create_function(env, "loop", NAPI_AUTO_LENGTH, loop, NULL, &f));
  CALL(napi_set_named_property(env, exports, "loop", f));
  return exports;
}
