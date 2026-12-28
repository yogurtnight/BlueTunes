#include "tab_list.h"

#include "color.h"
#include "dlist.h"
#include "osd_shared.h"
#include "tab_shared.h"

#include "lvgl.h"
#include "esp_log.h"

#include <stdint.h>
#include <string.h>

enum {
    kColorDivider = 0x666666,
};

// All pixels relative to the top-level corner
enum {
    kMenuOriginX_px = 7,
    kMenuOriginY_px = 7,

    kListOriginX_px = 8,
    kListOriginY_px = 35,

    kTextOffsetX_px = 0,
    kTextOffsetY_px = 2,

    kTextAdjustX_px = 0,
    kTextAdjustY_px = 13,
    kMaxRows        = 5,        // more rows than this move closer together
    kTightAdjustY_2px = 21,     // (in half pixels)
    kTightOffsetY_px = 2,
    kMostRows        = 6,        // more than this: the list scrolls
    kArrowOffsetX_px = 63,       // (on the divider's ends)
    kArrowTopY_px    = 34,
    kArrowBottomY_px = 97,

    kDividerOffsetX_px      = 65,
    kDividerOffsetYStart_px = 35,
    kDividerOffsetYEnd_px   = 98,

    kDividerWidth_px = 1,

    kRectBoundWidth_px = 1,

    kRectSelectedXOffset_px = 2,
    kRectSelectedYOffset_px = 3,
    kRectSelectedH_px  = 13,
    kRectSelectedW_px  = 58,
    kTightRectYOffset_px = 2,
    kTightRectH_px     = 11,
};

static const char* TAG = "TabList";

LV_IMG_DECLARE(img_arrow_up);
LV_IMG_DECLARE(img_arrow_down);

static const lv_point_t MenuOrigin = {.x = kMenuOriginX_px, .y = kMenuOriginY_px};
static const lv_point_t ListOrigin = {.x = kListOriginX_px, .y = kListOriginY_px};
static const lv_point_t TextOffset = {.x = kTextOffsetX_px, .y = kTextOffsetY_px};
static const lv_point_t TextAdjust = {.x = kTextAdjustX_px, .y = kTextAdjustY_px};
static const lv_point_t DividerOffset[] = {
    {.x = kMenuOriginX_px + kDividerOffsetX_px, .y = kMenuOriginY_px + kDividerOffsetYStart_px},
    {.x = kMenuOriginX_px + kDividerOffsetX_px, .y = kMenuOriginY_px + kDividerOffsetYEnd_px},
};

OSD_Result_t TabList_Draw(void* arg)
{
    if (arg == NULL)
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    TabCollection_t* pList = (TabCollection_t*)(((Tab_DrawCtx_t*)arg)->pTabList);
    lv_obj_t* pScreen = (lv_obj_t*)(((Tab_DrawCtx_t*)arg)->pScreen);

    if ( (pList == NULL) || (pScreen == NULL) )
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    if (pList->pCurrent == NULL)
    {
        ESP_LOGE(TAG, "TabList current item is null");
        return kOSD_Result_Err_NullDataPtr;
    }

    size_t i = 0, Rows = 0, Current = 0;
    sys_dnode_t *pNode = NULL;
    SYS_DLIST_FOR_EACH_NODE(&pList->WidgetList, pNode)
    {
        if ((TabItem_t*)pNode == pList->pCurrent) Current = Rows;
        ++Rows;
    }
    // The selected row stays on the screen.
    if (Rows <= kMostRows) pList->First = 0;
    else if (Current < pList->First) pList->First = Current;
    else if (Current >= pList->First + kMostRows) pList->First = Current - kMostRows + 1;
    const bool Tight = Rows > kMaxRows;
    SYS_DLIST_FOR_EACH_NODE(&pList->WidgetList, pNode) {
        if (pNode == NULL)
        {
            // List is empty or we are at the tail
            break;
        }
        else
        {
            OSD_Widget_t *const pWidget = (OSD_Widget_t*)pNode;
            TabItem_t *const pItem = (TabItem_t*)pWidget;

            if (pItem->DataObj == NULL)
            {
                pItem->DataObj = lv_label_create(pScreen);
            }

            if (pList->pDividerObj == NULL)
            {
                pList->pDividerObj = lv_line_create(pScreen);
                lv_line_set_points(pList->pDividerObj, DividerOffset, ARRAY_SIZE(DividerOffset));
                lv_obj_set_style_line_width(pList->pDividerObj, kDividerWidth_px, LV_PART_MAIN);
                lv_obj_set_style_line_color(pList->pDividerObj, lv_color_hex(kColorDivider), LV_PART_MAIN);
            }

            const bool Hidden = i < pList->First || i >= pList->First + kMostRows;
            if (Hidden != lv_obj_has_flag(pItem->DataObj, LV_OBJ_FLAG_HIDDEN))
            {
                if (Hidden) lv_obj_add_flag(pItem->DataObj, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_clear_flag(pItem->DataObj, LV_OBJ_FLAG_HIDDEN);
            }
            const int Row = (int)i - (int)pList->First;

            const lv_point_t TextOrigin = {
                .x = MenuOrigin.x + ListOrigin.x + TextOffset.x + ( Row * TextAdjust.x ),
                .y = MenuOrigin.y + ListOrigin.y + TextOffset.y +
                     (Tight ? Row * kTightAdjustY_2px / 2 - kTightOffsetY_px : Row * TextAdjust.y),
            };

            // Styled again only when it becomes (un)selected: doing it on
            // every pass repainted the whole menu ~30 times a second.
            lv_style_t *const pStyle = pList->pCurrent == pItem ? OSD_GetStyleTextWhite() : OSD_GetStyleTextGrey();
            if (lv_obj_get_user_data(pItem->DataObj) != pStyle)
            {
                lv_obj_set_user_data(pItem->DataObj, pStyle);
                lv_obj_remove_style_all(pItem->DataObj);
                lv_obj_align(pItem->DataObj, LV_ALIGN_TOP_LEFT, TextOrigin.x, TextOrigin.y);
                lv_label_set_text_static(pItem->DataObj, Tr(pItem->Widget.Name));
                lv_obj_add_style(pItem->DataObj, pStyle, 0);
            }
            OSD_SetPos(pItem->DataObj, TextOrigin.x, TextOrigin.y);
            OSD_Raise(pItem->DataObj);

            if (pList->pCurrent == pItem)
            {
                if (pList->pSelectedObj == NULL)
                {
                    pList->pSelectedObj = lv_obj_create(pScreen);

                    // Disable the default scroll bar
                    lv_obj_remove_style_all(pList->pSelectedObj);

                    const lv_color_t AccentColor = (((Tab_DrawCtx_t*)arg)->AccentColor);

                    lv_obj_set_size(pList->pSelectedObj, kRectSelectedW_px, Tight ? kTightRectH_px : kRectSelectedH_px);
                    lv_obj_set_pos(pList->pSelectedObj, TextOrigin.x - kRectSelectedXOffset_px,
                                   TextOrigin.y - (Tight ? kTightRectYOffset_px : kRectSelectedYOffset_px));
                    lv_obj_set_style_border_color(pList->pSelectedObj, AccentColor, 0);
                    lv_obj_set_style_border_width(pList->pSelectedObj, kRectBoundWidth_px, 0);
                    lv_obj_set_style_bg_opa(pList->pSelectedObj, LV_OPA_0, 0);
                }
            }

            i++;
        }
    }

    for (int k = 0; k < 2; ++k)
    {
        const bool More = k == 0 ? pList->First > 0 : pList->First + kMostRows < Rows;
        if (More && pList->pArrows[k] == NULL)
        {
            pList->pArrows[k] = lv_img_create(pScreen);
            lv_img_set_src(pList->pArrows[k], k == 0 ? &img_arrow_up : &img_arrow_down);
            lv_obj_set_pos(pList->pArrows[k], MenuOrigin.x + kArrowOffsetX_px, MenuOrigin.y + (k == 0 ? kArrowTopY_px : kArrowBottomY_px));
        }
        else if (!More && pList->pArrows[k] != NULL)
        {
            lv_obj_del(pList->pArrows[k]);
            pList->pArrows[k] = NULL;
        }
    }

    // Draw the right-hand-side content associated with this menu item
    if (pList->pCurrent->Widget.fnDraw != NULL)
    {
        pList->pCurrent->Widget.fnDraw(pScreen);
    }

    return kOSD_Result_Ok;
}

OSD_Result_t TabList_OnTransition(void *arg)
{
    if (arg == NULL)
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    TabCollection_t* pList = (TabCollection_t*)(arg);

    lv_obj_t** ToDelete[] = {
        &pList->pDividerObj,
        &pList->pCurrent->DataObj,
        &pList->pSelectedObj,
        &pList->pArrows[0],
        &pList->pArrows[1],
    };

    for (size_t i = 0; i < ARRAY_SIZE(ToDelete); i++)
    {
        if (*ToDelete[i] != NULL)
        {
            lv_obj_del(*ToDelete[i]);
            *(ToDelete[i]) = NULL;
        }
    }

    sys_dnode_t *pNode = NULL;
    SYS_DLIST_FOR_EACH_NODE(&pList->WidgetList, pNode) {
        if (pNode == NULL)
        {
            // List is empty or we are at the tail
            break;
        }
        else
        {
            OSD_Widget_t *const pWidget = (OSD_Widget_t*)pNode;
            TabItem_t *const pItem = (TabItem_t*)pWidget;

            if (pItem->DataObj != NULL)
            {
                lv_obj_del(pItem->DataObj);
                pItem->DataObj = NULL;
            }
        }
    }

    if (pList->pCurrent->Widget.fnOnTransition != NULL)
    {
        pList->pCurrent->Widget.fnOnTransition(NULL);
    }

    return kOSD_Result_Ok;
}
