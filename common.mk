
ifndef QCONFIG
QCONFIG=qconfig.mk
endif
include $(QCONFIG)

NAME=RTSE-UbiSquad



#This has to be included last
include $(MKFILES_ROOT)/qtargets.mk
