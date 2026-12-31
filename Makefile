# New Card: a Leaf 0.14 app that makes a Leaf 1.0 card in the second slot.
#
#   make test                             the engine on made-up cards, in Docker
#   make test-ui                          the screens, with a made-up engine
#   make package-platform PLATFORM=mlp1   build/mlp1/package/NewCard.pak
#   make package-smoke                    the same, zipped and checked
#   make test-stock STOCK="ROOTFS.IMG..."  the pak in stock's own root
LOCK = $(shell python3 -c 'import json;print(json.load(open("release-lock.json"))["$(1)"])')
IMAGE ?= $(call LOCK,mlp1_toolchain_image)
CATASTROPHE_DIR ?= $(abspath ../Catastrophe)
IN = docker run --rm -v "$(CURDIR)":/w -w /w $(IMAGE)
ENGINE = src/main.c src/card.c src/disk.c src/image.c src/table.c src/copy.c src/saves.c src/fetch.c src/ipc.c
CC_ENGINE = aarch64-buildroot-linux-gnu-gcc -std=gnu11 -O2 -Wall -Wextra -Werror -D_FILE_OFFSET_BITS=64 -static \
	-Ibuild/tools/include $(1) $(ENGINE) -o $(2) -Lbuild/tools/lib -llzma -lcrypto -lpthread

# A clean clone makes up its own xylem image
build/test/body.json:
	mkdir -p build/test # by the container it would belong to root
	docker build -q -t newcard-test test > /dev/null
	docker run --rm -v "$(CURDIR)":/w newcard-test python3 /w/test/make-image.py
# Side by side; about a minute and a half
test: build/newcard-engine-test build/newcard-get-test build/test/body.json
	docker build -q -t newcard-test test > /dev/null
	test/run.sh "full keep" "cuts:prepared cuts:cleared cuts:half-image" "cuts:image cuts:formatted cuts:half-copy" \
		"cuts:copied cuts:checked cuts:commit-tail" "cuts:commit-loader cuts:commit-table" "card files bad hidden" random:1 random:2 \
		"stop twins" "moved states old_full:ext4" "moved_keep old_full:vfat" saturn "fetch fetch_make" fetch_wrong fetch_network

.PHONY: engine test test-ui test-stock package-platform package-mlp1 package-smoke clean
engine: build/newcard-engine
build/tools/bin/sfdisk: scripts/build-tools.sh release-lock.json
	python3 scripts/fetch-sources.py
	$(IN) sh scripts/build-tools.sh
build/newcard-engine: $(ENGINE) src/nc.h build/tools/bin/sfdisk
	$(IN) sh -c '$(call CC_ENGINE,,$@) && aarch64-buildroot-linux-gnu-strip $@'
build/newcard-engine-test: $(ENGINE) src/nc.h build/tools/bin/sfdisk
	$(IN) $(call CC_ENGINE,-g -DNEWCARD_TEST,$@)

# libcurl is stock's own, so this one isn't static
GET = -std=gnu11 -O2 -Wall -Wextra -Werror -D_FILE_OFFSET_BITS=64 src/get.c -lcurl -o
build/newcard-get: src/get.c src/nc.h
	mkdir -p build
	$(IN) sh -c 'aarch64-buildroot-linux-gnu-gcc $(GET) $@ && aarch64-buildroot-linux-gnu-strip $@'
build/newcard-get-test: src/get.c src/nc.h test/Dockerfile
	mkdir -p build
	docker build -q -t newcard-test test > /dev/null
	docker run --rm -v "$(CURDIR)":/w -w /w newcard-test gcc $(GET) $@

# The app, from Catastrophe at the pinned commit whatever the checkout has out
CATASTROPHE = $(call LOCK,catastrophe_commit)
APP = src/app.c src/ipc.c build/catastrophe/include/cjson/cJSON.c
build/catastrophe/include/catastrophe.h: release-lock.json
	mkdir -p build/catastrophe
	git -C "$(CATASTROPHE_DIR)" archive $(CATASTROPHE) include res | tar -x -C build/catastrophe
	touch $@
build/newcard: src/app.c src/ipc.c src/nc.h build/catastrophe/include/catastrophe.h
	$(IN) sh -c 'aarch64-buildroot-linux-gnu-gcc -std=gnu11 -O2 -mcpu=cortex-a55 -ffunction-sections -fdata-sections -DNDEBUG \
		-DPLATFORM_MLP1 -Wall -Wextra -Wno-unused-parameter -Ibuild/catastrophe/include \
		-I/opt/mlp1-toolchain/aarch64-buildroot-linux-gnu/sysroot/usr/include/SDL2 $(APP) -o $@ \
		-Wl,--gc-sections -lSDL2 -lSDL2_ttf -lSDL2_image -lm -lpthread && aarch64-buildroot-linux-gnu-strip $@'

package-platform:
	@[ "$(PLATFORM)" = mlp1 ] || { echo "New Card runs on stock mlp1 only: make package-platform PLATFORM=mlp1" >&2; exit 1; }
	$(MAKE) package-mlp1
package-mlp1: build/newcard build/newcard-engine build/newcard-get
	python3 scripts/package.py
package-smoke: package-mlp1
	python3 scripts/package-smoke.py
test-stock: package-smoke
	docker build -q -t newcard-test test > /dev/null
	test/stock.sh $(STOCK)

build/newcard-linux-mlp1: DEVICE = -DPLATFORM_MLP1
build/newcard-linux build/newcard-linux-mlp1: src/app.c src/ipc.c src/nc.h test/ui.Dockerfile build/catastrophe/include/catastrophe.h
	docker build -q -t newcard-ui -f test/ui.Dockerfile test > /dev/null
	docker run --rm -v "$(CURDIR)":/w -w /w newcard-ui sh -c 'gcc -std=gnu11 -g -O1 -fsanitize=address,undefined -Wall -Wextra \
		-Wno-unused-parameter $(DEVICE) -Ibuild/catastrophe/include $(APP) -o $@ \
		$$(pkg-config --cflags --libs sdl2 SDL2_ttf SDL2_image) -lm -lpthread'
UI = docker run --rm -v "$(CURDIR)":/w -e NAME=1 -e APP=newcard-linux$(1) newcard-ui python3 -u /w/test/ui.py
test-ui: build/newcard-linux build/newcard-linux-mlp1
	@mkdir -p build/ui; for c in path stop cards refuse term states goon fetch; do \
		$(call UI,) $$c > build/ui/$$c.log 2>&1 & pids="$$pids $$!"; done; \
	$(call UI,-mlp1) device > build/ui/device.log 2>&1 & pids="$$pids $$!"; \
	bad=0; for p in $$pids; do wait $$p || bad=1; done; cat build/ui/*.log; exit $$bad

clean:
	rm -rf build
