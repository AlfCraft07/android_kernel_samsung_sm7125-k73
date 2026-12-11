#include <linux/dma-mapping.h>
#include <linux/device.h>
#include <linux/module.h>
#include <linux/qtee_shmbridge.h>

static struct device *shmbridge_dev;

bool qtee_shmbridge_is_enabled(void) { return false; }
EXPORT_SYMBOL_GPL(qtee_shmbridge_is_enabled);

int qtee_shmbridge_allocate_shm(size_t size, struct qtee_shm *shm)
{
	dma_addr_t dma_handle;

	if (!shm || !shmbridge_dev)
		return -EINVAL;

	size = PAGE_ALIGN(size);
	shm->vaddr = dma_alloc_coherent(shmbridge_dev, size, &dma_handle, GFP_KERNEL);
	if (!shm->vaddr)
		return -ENOMEM;

	shm->paddr = dma_handle;
	shm->size = size;
	return 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_allocate_shm);

void qtee_shmbridge_free_shm(struct qtee_shm *shm)
{
	if (!shm || !shm->vaddr || !shmbridge_dev)
		return;
	dma_free_coherent(shmbridge_dev, shm->size, shm->vaddr, shm->paddr);
	shm->vaddr = NULL;
	shm->paddr = 0;
	shm->size = 0;
}
EXPORT_SYMBOL_GPL(qtee_shmbridge_free_shm);

int qtee_shmbridge_register(phys_addr_t paddr, size_t size, uint32_t *ns_vmid_list,
			    uint32_t *ns_vm_perm_list, uint32_t ns_vmid_num,
			    uint32_t tz_perm, uint64_t *handle) { return 0; }
EXPORT_SYMBOL_GPL(qtee_shmbridge_register);

int qtee_shmbridge_deregister(uint64_t handle) { return 0; }
EXPORT_SYMBOL_GPL(qtee_shmbridge_deregister);

int32_t qtee_shmbridge_query(phys_addr_t paddr) { return 0; }
EXPORT_SYMBOL_GPL(qtee_shmbridge_query);

void qtee_shmbridge_flush_shm_buf(struct qtee_shm *shm) { dma_wmb(); }
EXPORT_SYMBOL_GPL(qtee_shmbridge_flush_shm_buf);

void qtee_shmbridge_inv_shm_buf(struct qtee_shm *shm) { dma_rmb(); }
EXPORT_SYMBOL_GPL(qtee_shmbridge_inv_shm_buf);

static int __init qtee_shmbridge_init(void)
{
	shmbridge_dev = root_device_register("qtee_shmbridge");
	if (IS_ERR(shmbridge_dev))
		return PTR_ERR(shmbridge_dev);
	return dma_coerce_mask_and_coherent(shmbridge_dev, DMA_BIT_MASK(64));
}
subsys_initcall(qtee_shmbridge_init);