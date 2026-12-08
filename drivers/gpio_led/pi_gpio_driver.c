#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/sysfs.h>
#include <linux/of_address.h>
#include <linux/gpio/consumer.h>
#include <linux/mutex.h>
#include <linux/kernel.h>

//Offsets
#define GPFSEL2 0x08
#define GPSET0 0x1C
#define GPCLR0 0x28

static const struct of_device_id my_gpio_ids[] = {
	{ .compatible = "gemini,pi-gpio-driver",},
	{}
};
MODULE_DEVICE_TABLE(of, my_gpio_ids);

struct my_device_data {
	struct gpio_desc *led_gpio;
	struct mutex lock;
	int led_state;
	struct timer_list blink_timer;
	int blink_active;
};

static void my_led_blink_callback(struct timer_list *t){

	struct my_device_data *data = container_of(t, struct my_device_data, blink_timer);
	mutex_lock(&data->lock);

	if(data->blink_active){
		data->led_state = !data->led_state;
		gpiod_set_value(data->led_gpio, data->led_state);
		mod_timer(&data->blink_timer, jiffies + HZ);
	}
	mutex_unlock(&data->lock);

}

static ssize_t led_state_show(struct device *dev, struct device_attribute *attr, char *buf){
	/* Pull our driver context structure dynamically out of the device container */
	struct my_device_data *data = dev_get_drvdata(dev);
	int current_state;
	mutex_lock(&data->lock);
	current_state =  gpiod_get_value(data->led_gpio);
	mutex_unlock(&data->lock);
	return sysfs_emit(buf, "%d\n", current_state);
}

static ssize_t led_state_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count){
	
	struct my_device_data *data = dev_get_drvdata(dev);
	int ret, input_val;

	ret = kstrtoint(buf, 10, &input_val);
	if(ret < 0){
		dev_err(dev, "Invalid string format written to sysfs\n");
		return -EINVAL;
	}
	mutex_lock(&data->lock);
	if(input_val == 1){
		gpiod_set_value(data->led_gpio, 1);
		data->led_state = 1;
		dev_info(dev, "LED turned ON via sysfs control\n");
	}
	else if(input_val == 0){
		gpiod_set_value(data->led_gpio, 0);
		data->led_state = 0;
		dev_info(dev, "LED turned OFF via sysfs\n");
	}
	else{
		dev_err(dev, "Invalid parameter! Use 1 (ON) or 0 (OFF)\n");
		mutex_unlock(&data->lock);
		return -EINVAL;
	}
	mutex_unlock(&data->lock);
	return count;

}

/* Bind handlers to file descriptor node 'led_state' with read/write access */
static DEVICE_ATTR(led_state, 0644, led_state_show, led_state_store);

static ssize_t blink_control_show(struct device *dev, struct device_attribute *attr, char *buf){
	struct my_device_data *data = dev_get_drvdata(dev);
	int active;
	mutex_lock(&data->lock);
	active = data->blink_active;
	mutex_unlock(&data->lock);

	return sysfs_emit(buf, "%d\n", active);
}

static ssize_t blink_control_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count){
       struct my_device_data *data = dev_get_drvdata(dev);	
       int input;
	int ret;
       ret = kstrtoint(buf, 10, &input);
       if(ret) return ret;
       if(input != 0 && input != 1) return -EINVAL;
       mutex_lock(&data->lock);
      if(input == 0 && data->blink_active){
	      data->blink_active = 0;
	      pr_info("GPIO Driver: Deactivating background blinking loop.\n");
	      mutex_unlock(&data->lock);
	      del_timer_sync(&data->blink_timer);
	      mutex_lock(&data->lock);
	      data->led_state = 0;
	      gpiod_set_value(data->led_gpio, data->led_state);
	      mutex_unlock(&data->lock);
	      return count;
      }
      else if(input == 1 && !data->blink_active){
		data->blink_active = 1;
		pr_info("GPIO Driver: Activating background blinking loop.\n");
		mod_timer(&data->blink_timer, jiffies + HZ);
      }
      mutex_unlock(&data->lock);
      return count;
}

static DEVICE_ATTR_RW(blink_control);

static int my_gpio_probe(struct platform_device *pdev){
	
	struct my_device_data *data;
	int ret;
	pr_info("GPIO Driver: Probe started for %s\n", pdev->name);
	
	/* 2. Allocate memory for our private driver data */
	data = devm_kzalloc(&pdev->dev, sizeof(*data), GFP_KERNEL);
	if(!data) return -ENOMEM;
	
	mutex_init(&data->lock);
	timer_setup(&data->blink_timer, my_led_blink_callback, 0);
	data->blink_active = 0;

	data->led_gpio = devm_gpiod_get(&pdev->dev, "led", GPIOD_OUT_LOW);
	if(IS_ERR(data->led_gpio)){
		dev_err(&pdev->dev, "Failed to get GPIO descriptor\n");
		return PTR_ERR(data->led_gpio);
	}

	platform_set_drvdata(pdev, data);
	
	for(int i = 0; i < 3;i++){
		gpiod_set_value(data->led_gpio, 1);
		ssleep(1);
		gpiod_set_value(data->led_gpio,  0);
		ssleep(1);
	}
	
	ret = device_create_file(&pdev->dev, &dev_attr_led_state);
	if(ret) return ret;
	ret = device_create_file(&pdev->dev, &dev_attr_blink_control);
	if(ret){
		dev_err(&pdev->dev, "Failed to instantiate the sysfs entry node.\n");
		device_remove_file(&pdev->dev, &dev_attr_led_state);
		return ret;
	}
	return 0;
}

static int my_gpio_remove(struct platform_device *pdev){
	struct my_device_data *data = platform_get_drvdata(pdev);
	del_timer_sync(&data->blink_timer);
	device_remove_file(&pdev->dev, &dev_attr_led_state);
	device_remove_file(&pdev->dev, &dev_attr_blink_control);
	pr_info("GPIO Driver: Device removed.\n");
	return 0;
}

static struct platform_driver my_gpio_driver = {
	.probe = my_gpio_probe,
	.remove = my_gpio_remove,
	.driver = {
		.name = "my_pi_gpio_driver",
		.of_match_table = my_gpio_ids,
	},
};

module_platform_driver(my_gpio_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Dharsh");
MODULE_DESCRIPTION("Pi 2 Real  Hardware Platform Driver");

