#include <linux/module.h>
#include <linux/init.h>
#include <linux/sysfs.h>
#include <linux/mutex.h>
#include <linux/i2c.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/jiffies.h>
#include <linux/nvmem-provider.h>


MODULE_DESCRIPTION("EEPROM NVMEM I2C DRIVER");
MODULE_AUTHOR("DHARSH");
MODULE_LICENSE("GPL");

#define DRIVER_NAME         "at24c256_nvmem"
#define AT24C256_SIZE       32768   /* 32 KBytes total */
#define AT24C256_PAGE_SIZE  64      /* Physical internal page buffer */
#define AT24C256_TIMEOUT_MS 10      /* Hardware write safety ceiling */

struct at24c256_data {
    struct i2c_client *client;
    struct mutex lock;
    struct nvmem_device *nvmem;
};

/*
 * Hybrid ACK Polling:
 * 1. Initial sleep yields CPU during physical cell-tunneling floor (~1.5ms).
 * 2. Samples ACK every 500-1000us, cutting context switch overhead to ~1-3 wakeups.
 */
static int at24c256_wait_ready(struct i2c_client *client)
{
    unsigned long timeout = jiffies + msecs_to_jiffies(AT24C256_TIMEOUT_MS);
    uint8_t addr_buf[] = {0x00, 0x00};
    uint8_t dummy_read;
    int ret = 0;
    struct i2c_msg msgs[2] = {
	{
        .addr = client->addr,
        .flags = 0,
        .len = 2,
        .buf = addr_buf,
	},
	{
	.addr = client->addr,
	.flags = I2C_M_RD,
	.len = 1,
	.buf = &dummy_read,
	},
    };

    /* Physical write cycle takes at least 1.5ms */
    usleep_range(5000, 6000);

    do {
        ret = i2c_transfer(client->adapter, msgs, 2);
	if(ret == 2)
            return 0;

        usleep_range(1000, 1500);
    } while (time_before(jiffies, timeout));
    dev_err(&client->dev, "ACK poll last i2c_transfer ret=%d\n", ret);
    return -ETIMEDOUT;
}

/* --- NVMEM Provider Read Callback --- */
static int at24c256_nvmem_read(void *priv, unsigned int offset, void *val, size_t bytes)
{
    struct at24c256_data *data = priv;
    struct i2c_client *client = data->client;
    u8 addr_buf[2];
    struct i2c_msg msgs[2];
    int ret;

    if (offset >= AT24C256_SIZE)
        return 0;

    if (offset + bytes > AT24C256_SIZE)
        bytes = AT24C256_SIZE - offset;

    if (bytes == 0)
        return 0;

    mutex_lock(&data->lock);

    /* Message 1: 16-bit word address (Big Endian) */
    addr_buf[0] = (offset >> 8) & 0xFF;
    addr_buf[1] = offset & 0xFF;

    msgs[0].addr = client->addr;
    msgs[0].flags = 0;              /* Write */
    msgs[0].len = 2;
    msgs[0].buf = addr_buf;

    /* Message 2: Sequential Read via repeated-start */
    msgs[1].addr = client->addr;
    msgs[1].flags = I2C_M_RD;       /* Read */
    msgs[1].len = bytes;
    msgs[1].buf = val;

    ret = i2c_transfer(client->adapter, msgs, 2);
    mutex_unlock(&data->lock);

    if (ret < 0) {
        dev_err(&client->dev, "I2C read error: %d\n", ret);
        return ret;
    } else if (ret != 2) {
        dev_err(&client->dev, "Partial I2C transfer: %d of 2 msgs completed\n", ret);
        return -EIO;
    }

    return 0;
}

/* --- NVMEM Provider Write Callback with Page Slicing --- */
static int at24c256_nvmem_write(void *priv, unsigned int offset, void *val, size_t bytes)
{
    struct at24c256_data *data = priv;
    struct i2c_client *client = data->client;
    const u8 *buf = val;
    size_t bytes_written = 0;
    u8 *write_buf;
    int ret = 0;

    if (offset >= AT24C256_SIZE)
        return -EFBIG;

    if (offset + bytes > AT24C256_SIZE)
        bytes = AT24C256_SIZE - offset;

    if (bytes == 0)
        return 0;

    write_buf = kmalloc(2 + AT24C256_PAGE_SIZE, GFP_KERNEL);
    if (!write_buf)
        return -ENOMEM;

    mutex_lock(&data->lock);

    while (bytes_written < bytes) {
        unsigned int current_off = offset + bytes_written;
        size_t page_offset = current_off % AT24C256_PAGE_SIZE;
        size_t space_in_page = AT24C256_PAGE_SIZE - page_offset;
        size_t chunk_len = min(bytes - bytes_written, space_in_page);

        struct i2c_msg msg;

        write_buf[0] = (current_off >> 8) & 0xFF;
        write_buf[1] = current_off & 0xFF;
        memcpy(&write_buf[2], &buf[bytes_written], chunk_len);

        msg.addr = client->addr;
        msg.flags = 0;
        msg.len = 2 + chunk_len;
        msg.buf = write_buf;

        ret = i2c_transfer(client->adapter, &msg, 1);
        if (ret != 1) {
            dev_err(&client->dev, "Page write error at 0x%04x: %d\n", current_off, ret);
            if (ret >= 0)
                ret = -EIO;
            break;
        }

        /* Wait for internal physical burn cycle completion */
        ret = at24c256_wait_ready(client);
        if (ret) {
            dev_err(&client->dev, "EEPROM timed out during ACK poll at 0x%04x\n", current_off);
            break;
        }

        bytes_written += chunk_len;
    }

    mutex_unlock(&data->lock);
    kfree(write_buf);

    return ret < 0 ? ret : 0;
}

static int my_device_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
    struct at24c256_data *data;
    struct nvmem_config config = { };

    if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C)) {
        dev_err(&client->dev, "Adapter does not support I2C mode\n");
        return -EPFNOSUPPORT;
    }

    data = devm_kzalloc(&client->dev, sizeof(*data), GFP_KERNEL);
    if (!data)
        return -ENOMEM;

    data->client = client;
    mutex_init(&data->lock);
    i2c_set_clientdata(client, data);

    /* Configure NVMEM provider descriptors */
    config.dev = &client->dev;
    config.name = "at24c256-eeprom";
    config.id = NVMEM_DEVID_AUTO;
    config.owner = THIS_MODULE;
    config.type = NVMEM_TYPE_EEPROM;
    config.size = AT24C256_SIZE;
    config.word_size = 1;
    config.stride = 1;
    config.read_only = false;
    config.root_only = true;
    config.reg_read = at24c256_nvmem_read;
    config.reg_write = at24c256_nvmem_write;
    config.priv = data;

    data->nvmem = devm_nvmem_register(&client->dev, &config);
    if (IS_ERR(data->nvmem)) {
        dev_err(&client->dev, "Failed to register NVMEM device: %ld\n", PTR_ERR(data->nvmem));
        return PTR_ERR(data->nvmem);
    }

    dev_info(&client->dev, "Registered AT24C256 with Linux NVMEM subsystem (32KB)\n");
    return 0;
}


static const struct of_device_id of_eeprom_match[] = {
	{.compatible = "gemini,i2c-eeprom-driver"},
	{}
};
MODULE_DEVICE_TABLE(of, of_eeprom_match);

static const struct i2c_device_id i2c_eeprom_match[] = {
	{"custom-at24c256, 0"},
	{}
};
MODULE_DEVICE_TABLE(i2c, i2c_eeprom_match);

static struct i2c_driver eeprom_nvmem_driver = {
	.probe = my_device_probe,
	.driver = {
		.name = "i2c_eeprom_nvmem_driver",
		.of_match_table = of_eeprom_match,
	},
	.id_table = i2c_eeprom_match,
};

module_i2c_driver(eeprom_nvmem_driver);

