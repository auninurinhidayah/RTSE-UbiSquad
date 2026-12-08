
ifndef QCONFIG
QCONFIG=qconfig.mk
endif
include $(QCONFIG)

NAME=RTSE-UbiSquad
EXTRA_SRCVPATH += $(PROJECT_ROOT)/member1_sensor
EXTRA_SRCVPATH += $(PROJECT_ROOT)/member2_actuator
EXTRA_INCVPATH += $(PROJECT_ROOT)/include


#This has to be included last
include $(MKFILES_ROOT)/qtargets.mk
