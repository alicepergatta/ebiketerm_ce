# Default Community Edition (CE) overlay component.
# Business builds override this component by setting EBT_OVERLAY_DIR to a private repo.
idf_component_register(
    SRCS "ebt_edition_ce.c"
    INCLUDE_DIRS "include"
    REQUIRES ebiketerm_proto
)
