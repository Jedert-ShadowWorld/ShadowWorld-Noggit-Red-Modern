// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#include "FlattenBlurTool.hpp"

#include "TexturingTool.hpp"
#include <QMessageBox>
#include "RoadEditor.hpp"
#include <noggit/ActionManager.hpp>
#include <noggit/Input.hpp>
#include <noggit/Log.h>
#include <noggit/MapChunk.h>
#include <noggit/MapTile.h>
#include <noggit/MapView.h>
#include <noggit/Selection.h>
#include <noggit/texture_set.hpp>
#include <noggit/ui/CurrentTexture.h>
#include <noggit/ui/GroundEffectsTool.hpp>
#include <noggit/ui/texture_palette_small.hpp>
#include <noggit/ui/texture_swapper.hpp>
#include <noggit/ui/TexturePicker.h>
#include <noggit/ui/texturing_tool.hpp>
#include <noggit/ui/TexturingGUI.h>
#include <noggit/ui/tools/ToolPanel/ToolPanel.hpp>
#include <noggit/ui/tools/UiCommon/ImageMaskSelector.hpp>
#include <noggit/ui/tools/ViewToolbar/Ui/ViewToolbar.hpp>
#include <noggit/ui/windows/noggitWindow/NoggitWindow.hpp>
#include <noggit/World.h>

#include <QDockWidget>
#include <QTabBar>
#include <noggit/ui/TextureList.hpp>
#include <QVBoxLayout>
#include <QCursor>
#include <QMenu>
#include <QSettings>
#include <QStatusBar>

#include <random>

namespace Noggit
{
    TexturingTool::TexturingTool(MapView* mapView)
        : Tool{ mapView }
    {
        auto brushShortcut = [this, mapView] {
            return mapView->get_editing_mode() == editing_mode::paint && !NOGGIT_CUR_ACTION
                && (!_pages || _pages->currentIndex() != RoadPage);
        };
        auto textureShortcut = [this, brushShortcut] { return brushShortcut() && !grassActive(); };
        addHotkey("toggleTool"_hash, Hotkey{
            .onPress = [=] { _texturingTool->toggle_tool(); },
            .condition = textureShortcut,
            });

        addHotkey("setBrushLevelMinMax"_hash, Hotkey{
            .onPress = [=] { _texturingTool->toggle_brush_level_min_max(); },
            .condition = textureShortcut,
            });

        addHotkey("increaseRadius"_hash, Hotkey{
            .onPress = [=] { _texturingTool->change_radius(0.1f); },
            .condition = brushShortcut,
            });

        addHotkey("decreaseRadius"_hash, Hotkey{
            .onPress = [=] { _texturingTool->change_radius(-0.1f); },
            .condition = brushShortcut,
            });

        addHotkey("setBrushLevel0Pct"_hash, Hotkey{
            .onPress = [=] { _texturingTool->set_brush_level(0.0f); },
            .condition = textureShortcut,
            });

        addHotkey("setBrushLevel25Pct"_hash, Hotkey{
            .onPress = [=] { _texturingTool->set_brush_level(255.0f * 0.25f); },
            .condition = textureShortcut,
            });

        addHotkey("setBrushLevel50Pct"_hash, Hotkey{
            .onPress = [=] { _texturingTool->set_brush_level(255.0f * 0.5f); },
            .condition = textureShortcut,
            });

        addHotkey("setBrushLevel75Pct"_hash, Hotkey{
            .onPress = [=] { _texturingTool->set_brush_level(255.0f * 0.75f); },
            .condition = textureShortcut,
            });

        addHotkey("setBrushLevel100Pct"_hash, Hotkey{
            .onPress = [=] { _texturingTool->set_brush_level(255.0f); },
            .condition = textureShortcut,
            });

        addHotkey("toggleTexturePalette"_hash, Hotkey{
            .onPress = [=] { _show_texture_palette_window.toggle(); },
            .condition = [this, mapView] { return mapView->get_editing_mode() == editing_mode::paint && !NOGGIT_CUR_ACTION && !grassActive(); },
            });

        QObject::connect(mapView
            , &MapView::selectionUpdated
            , [=](std::vector<selection_type>& selection)
            {
              if ((_pages && _pages->currentIndex() != Texture) || mapView->isUiHidden() || _texturingTool->isHidden() || !_texturePickerNeedUpdate)
              {
                return;
              }

              _texturePickerDock->setVisible(true);
              _texturePicker->setMainTexture(_texturingTool->_current_texture);
              _texturePicker->getTextures(*selection.begin());

              _texturePickerNeedUpdate = false;
            }
        );
    }

    TexturingTool::~TexturingTool()
    {
        unload();
        delete _texturePickerDock;
        delete _texturePaletteDock;
        delete _textureBrowserDock;
        delete _texturingTool;
    }

    void TexturingTool::unload()
    {
        if (_roadEditor)
            _roadEditor->unload();
        if (_texturingTool)
        {
            _texturingTool->unload();
        }

        Tool::unload();
    }

    char const* TexturingTool::name() const
    {
        return "Texture Painter";
    }

    editing_mode TexturingTool::editingMode() const
    {
        return editing_mode::paint;
    }

    Ui::FontNoggit::Icons TexturingTool::icon() const
    {
        return Ui::FontNoggit::TOOL_TEXTURE_PAINT;
    }

    bool TexturingTool::grassActive() const
    {
        return _pages && _pages->currentIndex() == Grass;
    }

    bool TexturingTool::draftKey(int key, Qt::KeyboardModifiers mods)
    {
        if (grassActive() && key == Qt::Key_Escape && !mods)
            return _texturingTool->getGroundEffectsTool()->cancelGrassPick();
        return roadActive() && _roadEditor->draftKey(key, mods);
    }

    bool TexturingTool::roadActive() const
    {
        return _roadEditor && _roadEditor->enabled();
    }

    void TexturingTool::setupPages(MapView* mv)
    {
        // Keep the original painter alive (including Paint / Swap / Anim).
        // Only the visible page should contribute to the dock's scroll range.
        auto* texture = new QWidget(_texturingTool);
        texture->setLayout(_texturingTool->layout());
        auto* grass = _texturingTool->getGroundEffectsTool();
        grass->setParent(_texturingTool, Qt::Widget);
        grass->setMinimumWidth(0);
        auto* road = new QWidget(_texturingTool);
        _roadEditor = std::make_unique<RoadEditor>(*mv, *road, [this](bool palette)
        {
            // A second slot can use the same material. Both lists emit on selection change.
            if (auto* list = _textureBrowser->findChild<Ui::TextureList*>())
                list->clearSelection();
            if (auto* list = _texturePalette->findChild<QListWidget*>())
            {
                QSignalBlocker const guard(list);
                list->setCurrentRow(-1);
            }
            auto* dock = palette ? _texturePaletteDock : _textureBrowserDock;
            dock->show();
            dock->raise();
        });

        _texturingTool->setMaximumWidth(QWIDGETSIZE_MAX);
        auto* layout = new QVBoxLayout(_texturingTool);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setAlignment(Qt::AlignTop);
        _pages = new QTabBar(_texturingTool);
        _pages->setObjectName("terrainPaintPages");
        _pages->setExpanding(true);
        _pages->addTab(QObject::tr("Texture"));
        _pages->addTab(QObject::tr("Grass"));
        _pages->addTab(QObject::tr("Road"));
        layout->addWidget(_pages);
        layout->addWidget(texture);
        layout->addWidget(grass);
        layout->addWidget(road);
        grass->hide();
        road->hide();
        QObject::connect(_pages, &QTabBar::currentChanged, _texturingTool, [this, mv, texture, grass, road](int page)
        {
            _texturePickerNeedUpdate = false;
            _texturePickerDock->hide();
            texture->setVisible(page == Texture);
            grass->setVisible(page == Grass);
            road->setVisible(page == RoadPage);
            _roadEditor->setActive(page == RoadPage && mv->get_editing_mode() == editing_mode::paint);
            _textureBrowser->setRoadMode(_roadEditor->enabled());
            mv->update();
        });
    }

    void TexturingTool::setupUi(Ui::Tools::ToolPanel* toolPanel)
    {
        auto mv = mapView();
        /* Tool */
        _texturingTool = new Ui::texturing_tool(&mv->getCamera()->position, mv, &_show_texture_palette_window, mv);
        if (Road::available())
            setupPages(mv);
        toolPanel->registerTool(this, _texturingTool);

        // Connects
        QObject::connect(_texturingTool->texture_swap_tool()->texture_display()
            , &Noggit::Ui::current_texture::texture_dropped
            , [=](std::string const& filename)
            {
                mv->makeCurrent();
                OpenGL::context::scoped_setter const _(::gl, mv->context());

                _texturingTool->texture_swap_tool()->set_texture(filename);
            }
        );

        QObject::connect(_texturingTool->_current_texture
            , &Noggit::Ui::current_texture::texture_dropped
            , [=](std::string const& filename)
            {
                mv->makeCurrent();
                OpenGL::context::scoped_setter const _(::gl, mv->context());

                Noggit::Ui::selected_texture::set({ filename, mv->getRenderContext() });
            }
        );

        QObject::connect(_texturingTool->_current_texture, &Noggit::Ui::current_texture::clicked
            , [=]
            {
                _show_texture_browser_window.set(!_show_texture_browser_window.get());
            }
        );

        QObject::connect(_texturingTool, &Ui::texturing_tool::texturePaletteToggled,
            [=]()
            {
                _show_texture_palette_window.set(!_show_texture_palette_window.get());
            });

        setupTextureBrowser(mv);
        setupTexturePalette(mv);
        setupTexturePicker(mv);
    }

    void TexturingTool::setupTextureBrowser(MapView* mv)
    {
      // Dock
      _textureBrowserDock = new QDockWidget("Texture Browser", mv);
      _textureBrowserDock->setFeatures(QDockWidget::DockWidgetMovable
        | QDockWidget::DockWidgetFloatable
        | QDockWidget::DockWidgetClosable);
      _textureBrowserDock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea | Qt::LeftDockWidgetArea);
      mv->mainWindow()->addDockWidget(Qt::BottomDockWidgetArea, _textureBrowserDock);
      _textureBrowserDock->hide();

      QObject::connect(_textureBrowserDock, &QDockWidget::visibilityChanged,
        [=](bool visible)
        {
          if (mv->isUiHidden())
            return;

          mv->settings()->setValue("map_view/texture_browser", visible);
          mv->settings()->sync();
        });

      QObject::connect(mv, &QObject::destroyed, _textureBrowserDock, &QObject::deleteLater);
      // End Dock

      _textureBrowser = new Noggit::Ui::tileset_chooser(mv);
      _textureBrowserDock->setWidget(_textureBrowser);
      QObject::connect(mv, &QObject::destroyed, _textureBrowser, &QObject::deleteLater);

      QObject::connect(_textureBrowser, &Noggit::Ui::tileset_chooser::selected
        , [=](std::string const& filename)
        {
          mv->makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, mv->context());

          if (roadActive())
          {
            _roadEditor->chooseTexture(filename);
            return;
          }
          Noggit::Ui::selected_texture::set({ filename, mv->getRenderContext() });
          _texturingTool->_current_texture->set_texture(filename);
          _texturePicker->setMainTexture(_texturingTool->_current_texture);
          _texturePicker->updateSelection();
        }
      );

      QObject::connect(&_show_texture_browser_window, &Noggit::BoolToggleProperty::changed
        , [this, mv]
        {
          if (!(mv->get_editing_mode() == editing_mode::paint || mv->get_editing_mode() == editing_mode::stamp)
            || mv->isUiHidden())
          {
            QSignalBlocker const _(_show_texture_browser_window);
            _show_texture_browser_window.set(false);
            return;
          }

          QSignalBlocker const _(_textureBrowser);
          _textureBrowserDock->setVisible(_show_texture_browser_window.get());
        }
      );
    }

    void TexturingTool::setupTexturePalette(MapView* mv)
    {
      _texturePalette = new Noggit::Ui::texture_palette_small(mv->project(), mv->getWorld()->getMapID(), mv);

      // Dock
      _texturePaletteDock = new QDockWidget("Texture Palette", mv);
      _texturePaletteDock->setFeatures(QDockWidget::DockWidgetMovable
        | QDockWidget::DockWidgetFloatable
        | QDockWidget::DockWidgetClosable
      );

      _texturePaletteDock->setWidget(_texturePalette);
      _texturePaletteDock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);
      _texturePaletteDock->hide();

      QObject::connect(mv, &QObject::destroyed, _texturePaletteDock, &QObject::deleteLater);

      mv->mainWindow()->addDockWidget(Qt::BottomDockWidgetArea, _texturePaletteDock);
      // End Dock

      QObject::connect(_texturePaletteDock, &QDockWidget::visibilityChanged,
        [=](bool visible)
        {
          if (mv->isUiHidden())
            return;

          mv->settings()->setValue("map_view/texture_palette", visible);
          mv->settings()->sync();
        });

      QObject::connect(_texturePalette, &Noggit::Ui::texture_palette_small::selected
        , [=](std::string const& filename)
        {
          mv->makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, mv->context());

          if (roadActive())
          {
            _roadEditor->chooseTexture(filename);
            return;
          }
          Noggit::Ui::selected_texture::set({ filename, mv->getRenderContext() });
          _texturingTool->_current_texture->set_texture(filename);
        }
      );
      QObject::connect(mv, &QObject::destroyed, _texturePalette, &QObject::deleteLater);

      QObject::connect(&_show_texture_palette_window, &Noggit::BoolToggleProperty::changed
        , _texturePaletteDock, [=]
        {
          if (mv->get_editing_mode() != editing_mode::paint || mv->isUiHidden())
          {
            QSignalBlocker const _(_show_texture_palette_window);
            _show_texture_palette_window.set(false);
            return;
          }

          QSignalBlocker const _(_texturePalette);
          _texturePaletteDock->setVisible(_show_texture_palette_window.get());
        }
      );

      QObject::connect(_texturingTool->_current_texture, &Noggit::Ui::current_texture::texture_updated
        , [=]()
        {
          mv->getWorld()->notifyTileRendererOnSelectedTextureChange();
          _texturingTool->getGroundEffectsTool()->TextureChanged();
        }
      );
    }

    void TexturingTool::setupTexturePicker(MapView* mv)
    {
      // Dock
      _texturePickerDock = new QDockWidget("Texture picker", mv);
      _texturePickerDock->setFeatures(QDockWidget::DockWidgetMovable
        | QDockWidget::DockWidgetFloatable
        | QDockWidget::DockWidgetClosable);
      mv->mainWindow()->addDockWidget(Qt::BottomDockWidgetArea, _texturePickerDock);
      _texturePickerDock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);
      _texturePickerDock->setFloating(true);
      _texturePickerDock->hide();
      QObject::connect(mv, &QObject::destroyed, _texturePickerDock, &QObject::deleteLater);
      // End Dock

      _texturePicker = new Noggit::Ui::texture_picker(_texturingTool->_current_texture, mv);
      _texturePickerDock->setWidget(_texturePicker);
      QObject::connect(mv, &QObject::destroyed, _texturePicker, &QObject::deleteLater);

      QObject::connect(_texturePicker
        , &Noggit::Ui::texture_picker::set_texture
        , [=](scoped_blp_texture_reference texture)
        {
          mv->makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, mv->context());
          Noggit::Ui::selected_texture::set(std::move(texture));
        }
      );
      using Edit = Noggit::Ui::texture_picker::Edit;
      QObject::connect(_texturePicker, &Noggit::Ui::texture_picker::editLayer, mv,
        [this, mv](Edit op, int layer, int destination)
        {
          auto* chunk = _texturePicker->chunk();
          if (!chunk || !chunk->texture_set) return;
          auto& ts = *chunk->texture_set;
          int const count = static_cast<int>(ts.num());
          if (op != Edit::Add && (layer < 0 || layer >= count)) return;
          if (op == Edit::Left) destination = layer - 1;
          if (op == Edit::Right) destination = layer + 1;
          auto const selected = Noggit::Ui::selected_texture::get();
          if (op == Edit::Add || op == Edit::Replace)
          {
            if (!selected)
            {
              QMessageBox::information(mv, QObject::tr("Texture layers"), QObject::tr("Select a texture from the palette first."));
              return;
            }
            int const existing = ts.texture_id(*selected);
            if (existing >= 0)
            {
              _texturePicker->refreshLayers(existing);
              QMessageBox::information(mv, QObject::tr("Texture layers"), QObject::tr("Already on this chunk. Use Swap with... to move it."));
              return;
            }
            if (op == Edit::Add && count >= MAX_TEXTURE_LAYERS)
            {
              QMessageBox::information(mv, QObject::tr("Storage full"), QObject::tr("Remove or replace a layer first."));
              return;
            }
            if (op == Edit::Add && ts.num() >= ts.paintLayerLimit())
            {
              if (QMessageBox::question(mv, QObject::tr("Eight visible layers in use"),
                    QObject::tr("This layer will be saved but invisible in game. Add it as a hidden slot anyway?"),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
              if (_texturePicker->chunk() != chunk || chunk->texture_set.get() != &ts ||
                  ts.num() != count || ts.texture_id(*selected) >= 0) return;
            }
          }
          else if (op != Edit::Remove && (destination < 0 || destination >= count || destination == layer)) return;

          mv->makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, mv->context());
          auto* action = NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNKS_TEXTURE);
          action->registerChunkTextureChange(chunk);
          ts.apply_alpha_changes();
          if (op == Edit::Add) layer = ts.addTexture(*selected);
          else if (op == Edit::Remove) ts.eraseTexture(layer);
          else if (op == Edit::Replace) ts.replaceLayer(layer, *selected);
          else
          {
            ts.swap_layers(layer, destination);
            layer = destination;
          }
          ts.markDirty();
          chunk->mt->changed = true;
          NOGGIT_ACTION_MGR->endAction();
          _texturePicker->refreshLayers(layer);
          mv->update();
        });

      QObject::connect(_texturePicker, &Noggit::Ui::texture_picker::remove_unused_hidden_layers
        , [=]
        {
          auto* chunk = _texturePicker->chunk();
          if (!chunk || !chunk->texture_set)
            return;

          mv->makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, mv->context());

          auto* action = NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNKS_TEXTURE);
          // Capture the pre-edit state before the layer count changes.
          action->registerChunkTextureChange(chunk);
          int const removed = chunk->texture_set->trimLayersAbove(
            static_cast<std::size_t>(RETAIL_CLIENT_TEXTURE_LAYERS), true);
          if (removed > 0)
          {
            chunk->texture_set->markDirty();
            chunk->mt->changed = true;
          }
          NOGGIT_ACTION_MGR->endAction();

          _texturePicker->refreshIfTexturesChanged();
          mv->update();
        }
      );

      QObject::connect(_texturePicker, &Noggit::Ui::texture_picker::compact_hidden_layers
        , [=]
        {
          auto* chunk = _texturePicker->chunk();
          if (!chunk || !chunk->texture_set)
            return;

          mv->makeCurrent();
          OpenGL::context::scoped_setter const _(::gl, mv->context());

          auto* action = NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNKS_TEXTURE);
          // Capture the pre-edit state before the layer count changes.
          action->registerChunkTextureChange(chunk);
          int const removed = chunk->texture_set->compactLayersBelow(
            static_cast<std::size_t>(RETAIL_CLIENT_TEXTURE_LAYERS));
          if (removed < 0)
          {
            Log << "[Texture layers] Tile " << chunk->mt->index.x << "_" << chunk->mt->index.z
                << ": cannot compact into " << RETAIL_CLIENT_TEXTURE_LAYERS
                << " slots because more layers carry painted weight." << std::endl;
          }
          else if (removed > 0)
          {
            chunk->texture_set->markDirty();
            chunk->mt->changed = true;
          }
          NOGGIT_ACTION_MGR->endAction();

          _texturePicker->refreshIfTexturesChanged();
          mv->update();
          if (removed < 0)
            QMessageBox::information(mv, QObject::tr("Cannot compact"), QObject::tr("More than eight layers have weight. Swap a hidden layer into a visible slot or remove a layer first."));
        }
      );
    }

    void TexturingTool::registerMenuItems(QMenu* menu)
    {
        addMenuTitle(menu, "Texture Painter");
        addMenuItem(menu, "Texture Browser", Qt::Key_X, _show_texture_browser_window);
        addMenuItem(menu, "Texture palette", _show_texture_palette_window);
    }

    ToolDrawParameters TexturingTool::drawParameters() const
    {
        if (roadActive())
            return {};
        if (grassActive())
            return { .radius = _texturingTool->getGroundEffectsTool()->radius(), .cursor_type = CursorType::CIRCLE };
        auto cursorType = CursorType::CIRCLE;
        if (_texturingTool->getTexturingMode() == Noggit::Ui::texturing_mode::paint && _texturingTool->getImageMaskSelector()->isEnabled())
            cursorType = CursorType::STAMP;

        return
        {
            .radius = _texturingTool->brush_radius(),
            .inner_radius = _texturingTool->hardness(),
            .show_unpaintable_chunks = _texturingTool->show_unpaintable_chunks(),
            .cursor_type = cursorType,
        };
    }

    void TexturingTool::onSelected()
    {
        if (_roadEditor)
        {
            _roadEditor->setActive(_pages->currentIndex() == RoadPage);
            _textureBrowser->setRoadMode(_roadEditor->enabled());
        }
        auto mv = mapView();
        if (_texturingTool->getTexturingMode() == Noggit::Ui::texturing_mode::paint && _texturingTool->getImageMaskSelector()->isEnabled())
        {
            _texturingTool->updateMaskImage();
        }
        else if (_texturingTool->getTexturingMode() == Noggit::Ui::texturing_mode::ground_effect)
        {
            _texturingTool->getGroundEffectsTool()->updateTerrainUniformParams();
        }

        bool use_classic_ui = mv->settings()->value("classicUI", false).toBool();
        if (use_classic_ui)
        {
            if (_texturingTool->show_unpaintable_chunks())
            {
                mv->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_paintability_overlay = true;
            }
        }
        else
        {
            if (mv->getLeftSecondaryViewToolbar()->showUnpaintableChunk())
            {
                mv->getWorld()->renderer()->getTerrainParamsUniformBlock()->draw_paintability_overlay = true;
            }
        }

        auto showTextureBrowser = _show_texture_browser_window.get() || mv->settings()->value("map_view/texture_browser", false).toBool();
        auto showTexturePalette = _show_texture_palette_window.get() || mv->settings()->value("map_view/texture_palette", false).toBool();
        _textureBrowserDock->setVisible(!mv->isUiHidden() && showTextureBrowser);
        _texturePaletteDock->setVisible(!mv->isUiHidden() && showTexturePalette);
    }

    void TexturingTool::onDeselected()
    {
        if (!_pages)
            _texturingTool->getGroundEffectsTool()->hide();
        if (_roadEditor)
        {
            _roadEditor->setActive(false);
            _textureBrowser->setRoadMode(false);
        }

        QSignalBlocker const blocker1(_show_texture_palette_window);
        QSignalBlocker const blocker2(_show_texture_browser_window);
        QSignalBlocker const blocker3(_textureBrowserDock);
        _textureBrowserDock->setVisible(false);
        _texturePaletteDock->setVisible(false);
        _texturePickerDock->setVisible(false);
        _texturePickerNeedUpdate = false;
    }

    void TexturingTool::onTick(float deltaTime, TickParameters const& params)
    {
        if (roadActive())
            return;
        auto* grass = _texturingTool->getGroundEffectsTool();
        if (grassActive())
        {
            if (!params.left_mouse || params.mod_alt_down || params.mod_shift_down == params.mod_ctrl_down)
                grass->finishCellStroke();
            if (!params.left_mouse && !params.right_mouse)
            {
                auto const point = mapView()->mapFromGlobal(QCursor::pos());
                if (!mapView()->underMouse() || mapView()->childAt(point))
                {
                    grass->clearCellPreview();
                    _grassPreviewDelay = 0.f;
                }
                else if ((_grassPreviewDelay -= deltaTime) <= 0.f)
                {
                    _grassPreviewDelay = 0.12f;
                    grass->visitCell(point, Ui::GroundEffectsTool::CellInput::Preview, params.mod_ctrl_down);
                }
            }
            return;
        }
        if (!params.left_mouse)
        {
            return;
        }

        auto mv = mapView();

        if (_texturingTool->getTexturingMode() == Noggit::Ui::texturing_mode::ground_effect)
        {
            auto ge_tool = _texturingTool->getGroundEffectsTool();

            if (params.mod_shift_down)
            {
                if (ge_tool->brush_mode() == Noggit::Ui::ground_effect_brush_mode::exclusion)
                {
                    mv->getWorld()->paintGroundEffectCells(mv->cursorPosition(), ge_tool->radius(),
                        Noggit::GroundEffectBrush::Mode::Exclude, {}, false, [mv] {
                            NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNK_GROUND_EFFECT,
                                Noggit::ActionModalityControllers::eSHIFT | Noggit::ActionModalityControllers::eLMB);
                        });
                }
                else if (ge_tool->brush_mode() == Noggit::Ui::ground_effect_brush_mode::effect)
                {
                    auto effect = ge_tool->getSelectedGroundEffect();
                    std::string const texture = _texturingTool->_current_texture->filename();

                    // the paint targets the selected texture's layers and silently
                    // does nothing without one; say so instead (once per stroke,
                    // onTick fires every frame the button is held)
                    if (texture.empty() || texture == STRING_EMPTY_TEXTURE)
                    {
                        if (!_ge_brush_warning_shown)
                        {
                            mv->mainWindow()->statusBar()->showMessage("Ground effect brush: select a texture first - the effect is painted onto that texture's layers.", 2000);
                            _ge_brush_warning_shown = true;
                        }
                    }
                    // unsaved sets have id 0; painting that would clear instead
                    else if (!effect.has_value() || !effect->ID)
                    {
                        if (!_ge_brush_warning_shown)
                        {
                            mv->mainWindow()->statusBar()->showMessage("Ground effect brush: select a saved set first (unsaved sets have no id to paint).", 2000);
                            _ge_brush_warning_shown = true;
                        }
                    }
                    else if (!params.underMap)
                    {
                        NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNKS_LAYERINFO,
                            Noggit::ActionModalityControllers::eSHIFT
                            | Noggit::ActionModalityControllers::eLMB);
                        mv->getWorld()->paintGroundEffect(mv->cursorPosition(), ge_tool->radius(),
                            texture, effect->ID);
                        ge_tool->refreshOverlayForChunksInRange(mv->cursorPosition(), ge_tool->radius());
                    }
                }

            }
            else if (params.mod_ctrl_down && !params.underMap)
            {
                if (ge_tool->brush_mode() == Noggit::Ui::ground_effect_brush_mode::exclusion)
                {
                    mv->getWorld()->paintGroundEffectCells(mv->cursorPosition(), ge_tool->radius(),
                        Noggit::GroundEffectBrush::Mode::Restore, {}, false, [mv] {
                            NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNK_GROUND_EFFECT,
                                Noggit::ActionModalityControllers::eCTRL | Noggit::ActionModalityControllers::eLMB);
                        });
                }
                else if (ge_tool->brush_mode() == Noggit::Ui::ground_effect_brush_mode::effect)
                {
                    std::string const texture = _texturingTool->_current_texture->filename();

                    if (texture.empty() || texture == STRING_EMPTY_TEXTURE)
                    {
                        if (!_ge_brush_warning_shown)
                        {
                            mv->mainWindow()->statusBar()->showMessage("Ground effect brush: select a texture first - the clear removes the effect from that texture's layers.", 2000);
                            _ge_brush_warning_shown = true;
                        }
                    }
                    else
                    {
                        // ctrl clears the effect id from the layer
                        NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNKS_LAYERINFO,
                            Noggit::ActionModalityControllers::eCTRL
                            | Noggit::ActionModalityControllers::eLMB);
                        mv->getWorld()->paintGroundEffect(mv->cursorPosition(), ge_tool->radius(),
                            texture, 0);
                        ge_tool->refreshOverlayForChunksInRange(mv->cursorPosition(), ge_tool->radius());
                    }
                }
            }
        }
        else
        {
            if (params.mod_shift_down && params.mod_ctrl_down && params.mod_alt_down)
            {
                // clear chunk texture
                if (!params.underMap)
                {
                    NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNKS_TEXTURE,
                        Noggit::ActionModalityControllers::eSHIFT
                        | Noggit::ActionModalityControllers::eCTRL
                        | Noggit::ActionModalityControllers::eALT
                        | Noggit::ActionModalityControllers::eLMB);

                    mv->getWorld()->eraseTextures(mv->cursorPosition());
                }
            }
            else if (params.mod_ctrl_down && !mv->isUiHidden())
            {
                _texturePickerNeedUpdate = true;
                // Pick texture
                // _texturePickerDock->setVisible(true);
                // _texturePicker->setMainTexture(_texturingTool->_current_texture);
                // _texturePicker->getTextures(selection);
            }
            else  if (params.mod_shift_down && !!Noggit::Ui::selected_texture::get())
            {
                if ((params.displayMode == display_mode::in_3D && !params.underMap) || params.displayMode == display_mode::in_2D)
                {
                    auto image_mask_selector = _texturingTool->getImageMaskSelector();

                    if (NOGGIT_CUR_ACTION
                        && _texturingTool->getTexturingMode() == Noggit::Ui::texturing_mode::paint
                        && image_mask_selector->isEnabled()
                        && !image_mask_selector->getBrushMode())
                    {
                        return;
                    }

                    auto action = NOGGIT_ACTION_MGR->beginAction(mv, Noggit::ActionFlags::eCHUNKS_TEXTURE,
                        Noggit::ActionModalityControllers::eSHIFT
                        | Noggit::ActionModalityControllers::eLMB);

                    action->setPostCallback([this] { randomizeTexturingRotation(); });

                    if (_texturingTool->getTexturingMode() == Noggit::Ui::texturing_mode::paint
                        && image_mask_selector->isEnabled()
                        && !image_mask_selector->getBrushMode())
                        action->setBlockCursor(true);

                    _texturingTool->paint(mv->getWorld(), mv->cursorPosition(), deltaTime, *Noggit::Ui::selected_texture::get());

                    // a stroke can add a layer to the chunk the picker displays
                    if (_texturePickerDock->isVisible())
                    {
                        _texturePicker->refreshIfTexturesChanged();
                    }
                }
            }
        }
    }

    void TexturingTool::onMousePress(MousePressParameters const& params)
    {
        auto* grass = _texturingTool->getGroundEffectsTool();
        if (grassActive())
        {
            if (params.button == Qt::LeftButton && !params.mod_alt_down && !params.mod_space_down
                && !(params.mod_shift_down && params.mod_ctrl_down))
            {
                using Input = Ui::GroundEffectsTool::CellInput;
                auto input = params.mod_shift_down || params.mod_ctrl_down ? Input::Press : Input::Pick;
                grass->visitCell(params.mouse_position, input, params.mod_ctrl_down);
            }
            return;
        }
        if (roadActive())
        {
            _roadEditor->press(params);
            return;
        }
        if (params.button != Qt::MouseButton::LeftButton || !params.mod_ctrl_down)
        {
            return;
        }

        mapView()->doSelection(false, false);
    }

    void TexturingTool::onMouseRelease(MouseReleaseParameters const& params)
    {
        auto* grass = _texturingTool->getGroundEffectsTool();
        if (grassActive())
        {
            if (params.button == Qt::LeftButton)
                grass->finishCellStroke();
            return;
        }
        if (roadActive())
        {
            _roadEditor->release(params);
            return;
        }
        if (params.button == Qt::MouseButton::LeftButton)
        {
            _ge_brush_warning_shown = false;
        }
    }

    void TexturingTool::onMouseMove(MouseMoveParameters const& params)
    {
        auto* grass = _texturingTool->getGroundEffectsTool();
        if (grassActive())
        {
            if (params.left_mouse && !params.mod_space_down)
            {
                if (params.mod_alt_down && !params.mod_shift_down && !params.mod_ctrl_down)
                    grass->change_radius(params.relative_movement.dx() / XSENS);
                else if (!params.mod_alt_down && params.mod_shift_down != params.mod_ctrl_down)
                    grass->visitCell(params.mouse_position, Ui::GroundEffectsTool::CellInput::Drag, params.mod_ctrl_down);
            }
            return;
        }
        if (roadActive())
        {
            _roadEditor->move(params);
            return;
        }
        if (params.right_mouse)
        {
            if (params.mod_alt_down && !params.mod_shift_down && !params.mod_ctrl_down)
            {
                _texturingTool->change_hardness(params.relative_movement.dx() / 300.0f);
            }

            if (params.mod_space_down)
            {
                if (_texturingTool->getImageMaskSelector()->isEnabled())
                {
                    auto action = NOGGIT_ACTION_MGR->beginAction(mapView(), Noggit::ActionFlags::eDO_NOT_WRITE_HISTORY,
                        Noggit::ActionModalityControllers::eRMB
                        | Noggit::ActionModalityControllers::eSPACE);
                    _texturingTool->getImageMaskSelector()->setRotation(-params.relative_movement.dx() / XSENS * 10.f);
                    action->setBlockCursor(true);
                }
            }
        }

        if (params.left_mouse)
        {
            if (params.mod_alt_down && !params.mod_shift_down && !params.mod_ctrl_down)
            {
                _texturingTool->change_radius(params.relative_movement.dx() / XSENS);
            }

            if (params.mod_space_down)
            {
                _texturingTool->change_pressure(params.relative_movement.dx() / 300.0f);
            }
        }
    }

    void TexturingTool::postRender()
    {
        if (_roadEditor)
            _roadEditor->render();
    }

    void TexturingTool::onMouseWheel(MouseWheelParameters const& params)
    {
        if (grassActive() || roadActive())
            return;
        auto&& delta_for_range
        ([&](float range)
            {
                //! \note / 8.f for degrees, / 40.f for smoothness
                return (params.mod_ctrl_down ? 0.01f : 0.1f)
                    * range
                    // alt = horizontal delta
                    * (params.mod_alt_down ? params.event.angleDelta().x() : params.event.angleDelta().y())
                    / 320.f
                    ;
            }
        );

        if (params.mod_space_down)
        {
            _texturingTool->change_brush_level(delta_for_range(255.f));
        }
        else if (params.mod_alt_down)
        {
            _texturingTool->change_spray_size(delta_for_range(39.f));
        }
        else if (params.mod_shift_down)
        {
            _texturingTool->change_spray_pressure(delta_for_range(10.f));
        }
    }

    void TexturingTool::hidePopups()
    {
        _texturePalette->hide();
        _texturePickerDock->hide();
        _textureBrowserDock->hide();
    }

    void TexturingTool::randomizeTexturingRotation()
    {
        auto image_mask_selector = _texturingTool->getImageMaskSelector();
        if (!image_mask_selector->getRandomizeRotation())
            return;

        unsigned int ms = static_cast<unsigned>(QDateTime::currentMSecsSinceEpoch());
        std::mt19937 gen(ms);
        std::uniform_int_distribution<> uid(0, 360);

        image_mask_selector->setRotation(uid(gen));
    }
}
