#include <linux/module.h>
#include <linux/init.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/nvmem-consumer.h>
#include <linux/slab.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Dharsh");
MODULE_DESCRIPTION("Test consumer for AT24C256 NVMEM Cells");

static int consumer_test_probe(struct platform_device *pdev){
	struct device *dev = &pdev->dev;
	struct nvmem_cell *cell;
	size_t len = 0;
	void *buf;
	dev_info(dev, "Probing NVMEM consumer with valid struct device...\n");

	cell = devm_nvmem_cell_get(dev, "id");
	if(IS_ERR(cell)){
		dev_err(dev, "failed to get 'id' cell: %ld\n", PTR_ERR(cell));
		return PTR_ERR(cell);
	}

	buf = nvmem_cell_read(cell, &len);
	if(IS_ERR(buf)){
		dev_err(dev, "Failed to read 'id' cell: %ld\n", PTR_ERR(buf));
		return PTR_ERR(buf);
	}

	print_hex_dump(KERN_INFO, "nvmem_test [id]: ", DUMP_PREFIX_OFFSET, 16, 1, buf, len, true);
	kfree(buf);

	cell = devm_nvmem_cell_get(dev, "ink");
	if(IS_ERR(cell)){
		dev_err(dev, "Failed to get 'ink' cell: %ld\n", PTR_ERR(cell));
        return PTR_ERR(cell);
	}

	print_hex_dump(KERN_INFO, "nvmem_test [ink]: ", DUMP_PREFIX_OFFSET, 16, 1, buf, len, true);
	kfree(buf);

	return 0;
}

static const struct of_device_id consumer_of_match[] = {
	{.compatible = "custom,nvmem-consumer-test"},
	{},
};
MODULE_DEVICE_TABLE(of, consumer_of_match);

static struct platform_driver consumer_test_driver = {
	.probe = consumer_test_probe,
	.driver = {
		.name = "nvmem_consumer_test",
		.of_match_table = consumer_of_match,
	},
};

module_platform_driver(consumer_test_driver);

/*
static int __init nvmem_test_init(void)
{
    struct nvmem_cell *cell_id;
    struct nvmem_cell *cell_ink;
    size_t len = 0;
    void *buf;

    pr_info("nvmem_test: Looking up NVMEM cells...\n");

    // Lookup cell by DT compatible node name or global cell name
    cell_id = nvmem_cell_get(NULL, "id");
    if (IS_ERR(cell_id)) {
        pr_err("nvmem_test: Failed to get 'id' cell: %ld\n", PTR_ERR(cell_id));
    } else {
        buf = nvmem_cell_read(cell_id, &len);
        if (!IS_ERR(buf)) {
            print_hex_dump(KERN_INFO, "nvmem_test [cartridge_id]: ", 
                           DUMP_PREFIX_OFFSET, 16, 1, buf, len, true);
            kfree(buf);
        }
        nvmem_cell_put(cell_id);
    }

    cell_ink = nvmem_cell_get(NULL, "ink");
    if (IS_ERR(cell_ink)) {
        pr_err("nvmem_test: Failed to get 'ink' cell: %ld\n", PTR_ERR(cell_ink));
    } else {
        buf = nvmem_cell_read(cell_ink, &len);
        if (!IS_ERR(buf)) {
            print_hex_dump(KERN_INFO, "nvmem_test [ink_level]: ", 
                           DUMP_PREFIX_OFFSET, 16, 1, buf, len, true);
            kfree(buf);
        }
        nvmem_cell_put(cell_ink);
    }

    return 0;
}

static void __exit nvmem_test_exit(void)
{
    pr_info("nvmem_test: Exiting test module\n");
}

module_init(nvmem_test_init);
module_exit(nvmem_test_exit);
*/
