#ifndef AT32F403A_H
#define AT32F403A_H

#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))
#define REG16(addr) (*(volatile uint16_t *)(addr))
#define REG8(addr)  (*(volatile uint8_t  *)(addr))

/* SysTick */
#define SYST_CSR    REG32(0xE000E010)
#define SYST_RVR    REG32(0xE000E014)
#define SYST_CVR    REG32(0xE000E018)

/* CRM (Clock & Reset Management) */
#define CRM_CTRL      REG32(0x40021000)
#define CRM_CFG       REG32(0x40021004)
#define CRM_AHBEN     REG32(0x40021014)
#define CRM_APB2EN    REG32(0x40021018)
#define CRM_APB1EN    REG32(0x4002101C)
#define CRM_MISC1     REG32(0x40021030)
#define CRM_MISC2     REG32(0x40021054)

/* IOMUX */
#define IOMUX_REMAP   REG32(0x40010004)
#define IOMUX_REMAP2  REG32(0x4001001C)
#define IOMUX_REMAP6  REG32(0x40010030)

/* GPIO */
typedef struct {
  volatile uint32_t CFGLR;
  volatile uint32_t CFGHR;
  volatile uint32_t IDT;
  volatile uint32_t ODT;
  volatile uint32_t SCR;
  volatile uint32_t CLR;
  volatile uint32_t WPR;
} GPIO_TypeDef;

#define GPIOA ((GPIO_TypeDef *)0x40010800)
#define GPIOB ((GPIO_TypeDef *)0x40010C00)
#define GPIOC ((GPIO_TypeDef *)0x40011000)
#define GPIOD ((GPIO_TypeDef *)0x40011400)

/* GPIO 4-bit config values (CNF[1:0] << 2 | MODE[1:0]) */
#define GPIO_ANALOG   0x0
#define GPIO_IN_FLOAT 0x4
#define GPIO_IN_PUPD  0x8
#define GPIO_OUT_PP50 0x3
#define GPIO_OUT_PP10 0x1
#define GPIO_AF_PP50  0xB
#define GPIO_AF_PP10  0x9

static inline void gpio_cfg(GPIO_TypeDef *port, int pin, uint32_t cfg) {
  if (pin < 8) {
    uint32_t sh = pin * 4;
    port->CFGLR = (port->CFGLR & ~(0xFu << sh)) | (cfg << sh);
  } else {
    uint32_t sh = (pin - 8) * 4;
    port->CFGHR = (port->CFGHR & ~(0xFu << sh)) | (cfg << sh);
  }
}

/* XMC Bank 1 Subbank 4 (0x6C000000) */
#define XMC_BK1CTRL4  REG32(0xA0000018)
#define XMC_BK1TMG4   REG32(0xA000001C)
#define LCD_CMD       REG8(0x6C000000)
#define LCD_DATA      REG8(0x6C000001)

/* Timers */
typedef struct {
  volatile uint32_t CTRL1;
  volatile uint32_t CTRL2;
  volatile uint32_t STCTRL;
  volatile uint32_t IDEN;
  volatile uint32_t ISTS;
  volatile uint32_t SWEVT;
  volatile uint32_t CM1;
  volatile uint32_t CM2;
  volatile uint32_t CCTRL;
  volatile uint32_t CVAL;
  volatile uint32_t DIV;
  volatile uint32_t PR;
  volatile uint32_t RPR;
  volatile uint32_t C1DT;
  volatile uint32_t C2DT;
  volatile uint32_t C3DT;
  volatile uint32_t C4DT;
} TMR_TypeDef;

#define TMR2   ((TMR_TypeDef *)0x40000000)
#define TMR3   ((TMR_TypeDef *)0x40000400)
#define TMR4   ((TMR_TypeDef *)0x40000800)
#define TMR8   ((TMR_TypeDef *)0x40013400)
#define TMR12  ((TMR_TypeDef *)0x40001800)

/* ADC1 */
#define ADC1_STS      REG32(0x40012400)
#define ADC1_CTRL1    REG32(0x40012404)
#define ADC1_CTRL2    REG32(0x40012408)
#define ADC1_SPT1     REG32(0x4001240C)
#define ADC1_SPT2     REG32(0x40012410)
#define ADC1_OSQ1     REG32(0x4001242C)
#define ADC1_OSQ3     REG32(0x40012434)
#define ADC1_ODT      REG32(0x4001244C)

/* CRM BPDC (Backup Domain / 32.768kHz LEXT RTC) */
#define CRM_BPDC      REG32(0x40021020)

/* RTC */
#define RTC_CTRLH     REG32(0x40002800)
#define RTC_CTRLL     REG32(0x40002804)
#define RTC_DIVH      REG32(0x40002808)
#define RTC_DIVL      REG32(0x4000280C)
#define RTC_CNTH      REG32(0x40002818)
#define RTC_CNTL      REG32(0x4000281C)

/* PWC (Power Control) & SCB */
#define PWC_CTRL      REG32(0x40007000)
#define PWC_CTRLSTS   REG32(0x40007004)
#define SCB_SCR       REG32(0xE000ED10)

/* USART1 */
#define USART1_STS    REG32(0x40013800)
#define USART1_DT     REG32(0x40013804)
#define USART1_BAUDR  REG32(0x40013808)
#define USART1_CTRL1  REG32(0x4001380C)

#endif
