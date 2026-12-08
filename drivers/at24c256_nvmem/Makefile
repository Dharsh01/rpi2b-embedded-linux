KDIR := /home/dharsh/playground/buildroot/output/build/linux-custom
# Note: Use the cross-compiler provided by Buildroot
CROSS_COMPILE := /home/dharsh/playground/buildroot/output/host/bin/arm-linux-

obj-m += eeprom_nvmem_driver.o
obj-m += consumer_test_driver.o
all:
	$(MAKE) ARCH=arm CROSS_COMPILE=$(CROSS_COMPILE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
