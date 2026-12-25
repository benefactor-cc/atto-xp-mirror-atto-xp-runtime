CC ?= cc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic
ABI := vendor/attoxp/atto-xp-abi
INC := -Iinclude -I$(ABI)/include
APP_SRC := native/attoxp_handle_table.c native/attoxp_app.c native/attoxp_smoke.c $(ABI)/native/attoxp_wire.c
.PHONY: test asan tsan clean
test:
	mkdir -p .build
	$(CC) $(CFLAGS) -UNDEBUG -pthread native/attoxp_handle_table.c tests/handle_table_test.c -o .build/handle_table_test
	.build/handle_table_test
	$(CC) $(CFLAGS) -UNDEBUG -pthread native/attoxp_handle_table.c tests/production_refinement.c -o .build/production_refinement
	.build/production_refinement
	$(CC) $(CFLAGS) -UNDEBUG -pthread native/attoxp_handle_table.c tests/handle_revoke_test.c -o .build/handle_revoke_test
	.build/handle_revoke_test
	$(CC) $(CFLAGS) -UNDEBUG -pthread native/attoxp_handle_table.c tests/nonce_retirement_test.c -o .build/nonce_retirement_test
	.build/nonce_retirement_test
	$(CC) $(CFLAGS) -UNDEBUG $(INC) -pthread $(APP_SRC) tests/app_test.c -o .build/app_test
	.build/app_test
	$(CC) $(CFLAGS) -UNDEBUG $(INC) -pthread $(APP_SRC) tests/app_cross_scene_wave55_20261105.c -o .build/app_cross_scene_wave55
	.build/app_cross_scene_wave55
asan:
	$(MAKE) test CFLAGS="$(CFLAGS) -fsanitize=address,undefined -fno-omit-frame-pointer"
tsan:
	mkdir -p .build
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic -fsanitize=thread -UNDEBUG $(INC) -pthread $(APP_SRC) tests/app_test.c -o .build/app_test_tsan
	.build/app_test_tsan
clean:
	rm -rf .build
