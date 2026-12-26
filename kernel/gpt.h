#define LOG_SECTORS 1040u
#define ENTRIES 128u
struct header {
	char signature[8];
	uint32_t revision,size,crc,reserved;
	uint64_t self,alternate,first,last;
	uint8_t guid[16];
	uint64_t table;
	uint32_t entries,stride,table_crc;
} __attribute__((packed));
struct part { uint8_t type[16],guid[16]; uint64_t first,last,flags; uint16_t name[36]; } __attribute__((packed));
struct gpt {
	struct header h;
	struct part part[ENTRIES];
};
_Static_assert(sizeof(struct part)==128,"GPT entry");
extern const uint8_t linux_fs[16],bios_boot[16],efi_system[16];
int gpt_read(const struct disk *,struct gpt *);
void gpt_empty(const struct disk *,struct gpt *);
int gpt_write(const struct disk *,struct gpt *);
int gpt_gap(const struct gpt *,uint64_t,uint64_t *,uint64_t *);
void gpt_name(struct part *,const char *);
int gpt_named(const struct part *,const char *);
void guid(uint8_t *);
