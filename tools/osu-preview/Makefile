R := ../..
CFLAGS ?= -O2
CFLAGS += -std=gnu11 -Wall -Istub -I$(R)
SRC := sim.c $(addprefix $(R)/,anim.c draw.c theme.c render.c font.c tune.c osu.c host/osu_map.c)

osu-preview: $(SRC) $(wildcard $(R)/*.h) $(R)/host/osu_map.h
	$(CC) $(CFLAGS) -o $@ $(SRC) -lm -lz

clean:
	rm -f osu-preview

.PHONY: clean
