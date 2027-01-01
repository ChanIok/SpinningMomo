import type { VariantProps } from 'class-variance-authority'
import { cva } from 'class-variance-authority'

export { default as Button } from './Button.vue'

export const buttonVariants = cva(
  "inline-flex items-center justify-center gap-2 whitespace-nowrap rounded-md text-sm font-medium select-none transition-all disabled:pointer-events-none disabled:opacity-50 [&_svg]:pointer-events-none [&_svg:not([class*='size-'])]:size-4 shrink-0 [&_svg]:shrink-0 outline-none focus-visible:border-ring focus-visible:ring-ring/50 focus-visible:ring-[3px] aria-invalid:ring-destructive/20 dark:aria-invalid:ring-destructive/40 aria-invalid:border-destructive",
  {
    variants: {
      variant: {
        default: 'bg-primary text-primary-foreground hover:bg-primary/90',
        destructive:
          'bg-destructive text-destructive-foreground hover:bg-destructive/90 focus-visible:ring-destructive/20 dark:focus-visible:ring-destructive/40',
        outline:
          'bg-foreground/[0.07] text-foreground hover:bg-foreground/[0.12] active:bg-foreground/[0.15] dark:bg-white/[0.09] dark:hover:bg-white/[0.15] dark:active:bg-white/[0.19]',
        /** 字段触发器：与 Input / SelectTrigger 同源的无边框填充表面，用于取色器、调色板等自定义值选择器 */
        field:
          'border border-transparent bg-field font-normal text-foreground transition-[color,background-color,border-color,box-shadow] duration-150 hover:bg-field-hover focus-visible:border-transparent focus-visible:bg-field-focus focus-visible:ring-[2px] focus-visible:ring-ring/35 data-[state=open]:bg-field-focus data-[state=open]:ring-[2px] data-[state=open]:ring-ring/35 dark:focus-visible:ring-ring/40 dark:data-[state=open]:ring-ring/40',
        secondary: 'bg-secondary text-secondary-foreground  hover:bg-secondary/80',
        ghost: 'hover:bg-accent hover:text-accent-foreground dark:hover:bg-accent/50',
        /** 图库侧栏加号、工具条/灯箱图标按钮等：与 SettingsSidebar 同源 sidebar token */
        sidebarGhost:
          'text-sidebar-foreground transition-colors duration-200 ease-out hover:bg-sidebar-hover hover:text-sidebar-accent-foreground focus-visible:border-transparent focus-visible:ring-2 focus-visible:ring-sidebar-ring focus-visible:ring-offset-2',
        /** 图库筛选按钮基态：与 sidebar token 对齐，但不强制侧栏前景色 */
        toolbarFilter:
          'text-sidebar-foreground transition-colors duration-200 ease-out hover:bg-sidebar-hover hover:text-sidebar-accent-foreground focus-visible:border-transparent focus-visible:ring-2 focus-visible:ring-sidebar-ring focus-visible:ring-offset-2',
        /** 图库筛选按钮选中态：与 sidebar accent 保持一致 */
        toolbarFilterActive:
          'bg-sidebar-accent text-sidebar-accent-foreground transition-colors duration-200 ease-out hover:bg-sidebar-accent/80 focus-visible:border-transparent focus-visible:ring-2 focus-visible:ring-sidebar-ring focus-visible:ring-offset-2',
        link: 'text-primary underline-offset-4 hover:underline',
      },
      size: {
        default: 'h-9 px-4 py-2 has-[>svg]:px-3',
        sm: 'h-8 rounded-md gap-1.5 px-3 has-[>svg]:px-2.5',
        /** 图库筛选触发按钮的紧凑尺寸 */
        'filter-sm': 'h-8 max-w-[240px] shrink-0 gap-1.5 px-2 text-xs has-[>svg]:px-2',
        lg: 'h-10 rounded-md px-6 has-[>svg]:px-4',
        icon: 'size-9',
        'icon-sm': 'size-8',
        'icon-xs': 'size-6',
        'icon-lg': 'size-10',
      },
    },
    defaultVariants: {
      variant: 'default',
      size: 'default',
    },
  }
)

export type ButtonVariants = VariantProps<typeof buttonVariants>
