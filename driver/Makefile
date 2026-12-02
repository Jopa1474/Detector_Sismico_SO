
obj-m += seismic.o

seismic-objs := seismic_driver.o seismic_sim.o seismic_usb.o

KDIR := /lib/modules/$(shell uname -r)/build

all:
	$(MAKE) -C $(KDIR) M="$(CURDIR)" modules

clean:
	$(MAKE) -C $(KDIR) M="$(CURDIR)" clean
