# Decomp-specific build inputs: the decomp's file list, its link map and the
# decomp sources the hook scripts rewrite. Kept out of the published source.
GAME_SRCS       := $(shell cat ../upstream/game_sources.txt)
DECOMP_MAP      := $(DECOMP)/build/u/ge007.u.map
ACTOR_HOOK_SRCS := chr objecthandler gunfire model bondview2
UPSTREAM_C      := ../upstream/wii_names.c
