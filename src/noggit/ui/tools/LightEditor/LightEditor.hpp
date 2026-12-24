// This file is part of Noggit3, licensed under GNU General Public License (version 3).

#ifndef NOGGIT_LIGHTEDITOR_HPP
#define NOGGIT_LIGHTEDITOR_HPP

#include <QWidget>
#include <noggit/MapView.h>
#include <QtWidgets/qtreewidget.h>
#include <cstdint>
#include <noggit/TileIndex.hpp>
#include <noggit/formats/wdt/RetailMapLights.hpp>
#include <functional>
#include <optional>

class LightViewPreview;
class LightViewEditor;
class Sky;
class SkyParam;
class SceneObject;

class QPushButton;
class QDoubleSpinBox;
class QDial;
class QSpinBox;
class QListWidget;
class QComboBox;
class QTabWidget;
class QCheckBox;
class QStackedWidget;
class QVBoxLayout;

namespace Noggit::Ui::Tools
{

	static const std::map <int, std::string> sky_color_names_map = {
		{0	, "Light Direct (diffuse)"},
		{1	, "Light Ambiant - Sky"},
		{2	, "Sky Top"},
		{3	, "Sky Midle"},
		{4	, "Sky Band 1"},
		{5	, "Sky Band 2"},
		{6	, "Sky Smog"},
		{7	, "Base Fog"},
		{8	, "Shadow Opacity(Unused)"}, //Unknown/unused in 3.3.5. in new format this row was remvoed and moved to index 17 (after river far)
		{9	, "Sun"},
		{10	, "Cloud Sun"},
		{11	, "Cloud Emissive"},
		{12	, "Cloud Layer 1 Ambiant"},
		{13	, "Cloud Layer 2 Ambiant"}, // Unknown / unused in 3.3.5 ? This value was ported to Cloud Layer 2 Ambient Color in the new format
		{14	, "Ocean Shallow"},
		{15	, "Ocean Deep"},
		{16	, "River Shallow"},
		{17	, "River Deep"}
	};

	static const std::map <int, std::string> sky_float_values_names_map = {
	{0	, "Fog Distance"},
	{1	, "Fog Multiplier"},
	{2	, "Celestial Glow Through"},
	{3	, "Cloud Density"},
	{4	, "Unkown/Unused1"},
	{5	, "Unkown/Unused2"}
	 };

	// last official light.dbc id naming from .lit client files
	int constexpr blizzlikeNameDefinitionsEnd = 418;
	// last blizzzard light.dbc id
	int constexpr blizzlikeSkiesEndWrath = 2538;

	static std::unordered_map <int, std::string> light_names_map;

	class LightEditor;

	class LightningInfoDialog : public QWidget
	{
		Q_OBJECT
	public:
		LightningInfoDialog(LightEditor* editor, QWidget* parent = nullptr);

	// private:
		// current lightning info preview widgets
		LightEditor* _editor;

		QDial* _time_dial;
		QSpinBox* TimeSelectorHour;
		QSpinBox* TimeSelectorMin;

		QLabel* _highest_weight_sky_label;
		QLabel* _current_lightning_colors_labels[18]{ 0 };
		QLabel* _current_lightning_floats_labels[6]{ 0 };

		QLabel* _river_shallow_alpha_label_label;
		QLabel* _river_deep_alpha_label;
		QLabel* _ocean_shallow_alpha_label;
		QLabel* _ocean_deep_alpha_label;
		QLabel* _glow_label;
		QLabel* _highlight_label;
	};

  class LightEditor : public QWidget
  {
  public:
    LightEditor(MapView* map_view, QWidget* parent = nullptr);

		void UpdateToolTime(); // update on time change
		void updateActiveLights(); // only need to update on position change
		void updateLightningInfo(); // needs to be updated on time change AND position change

		void UpdateWorldTime();
		void updateLightning();
		void clearViewportSelection();
		bool pickAtmosphere(glm::vec2 mouse, glm::vec2 viewport, glm::mat4 const& viewProjection,
		                    std::optional<glm::vec3> terrainHit, bool currentOnly);
		void clearAtmospherePin();
		void refreshTerrainSample();
		void selectMapPointLight(std::uint32_t id);
		std::optional<std::uint32_t> applyMapPoint(Formats::RetailMapLights::PointLight const&, bool add);
		void saveMapPoints();
		std::optional<glm::vec3> movableLightPosition(std::uint64_t* selectionKey = nullptr) const;
		void moveSelectedLight(glm::vec3 const& position);
        void queueSelectedLightMove(glm::vec3 const& position);
		void showZoneLightVertex(unsigned zoneId, unsigned pointId, glm::vec2 position);
		bool canUndoZoneLightVertex() const;
		bool undoZoneLightVertex();
		QWidget* createLightPlacementControls(QWidget* parent);
		void refreshLightPlacement();
		std::optional<glm::vec3> lightPositionAtCursor(SceneObject** reference = nullptr) const;
        bool eventFilter(QObject* watched, QEvent* event) override;
        std::function<void()> _copy_light, _cut_light, _paste_light, _undo_light, _delete_light;
		bool isMapPointEditing() const;
		bool isTerrainLightingEditing() const;
		bool isAtmosphereEditing() const;
		bool isRetailLighting() const { return _retail; }
		void inspectTerrainLight(MapChunk const& chunk, glm::vec3 position);
		static int shadowSampleAt(MapChunk const& chunk, glm::vec3 position);

    World* _world;
    MapView* _map_view;

		LightningInfoDialog* _lightning_info_dialog;

  private:
		std::optional<std::pair<std::uint64_t, glm::vec3>> _queued_light_move;
        bool _light_move_scheduled = false;

		struct LightObjectReference
		{
			std::uint64_t lightKey;
			unsigned uid;
			glm::mat4 transform;
			QString name;
		};
		std::optional<LightObjectReference> _light_object_reference;
		int _object_placement_mode = 0;
		std::vector<QWidget*> _placement_controls;
		bool useLightObjectReference(SceneObject& object, glm::vec3 const& position);

		void clearAtmosphereSelection();
		QPushButton* _delete_retail_light = nullptr;
		std::function<void()> _clear_map_point;
		std::function<std::optional<std::uint32_t>(Formats::RetailMapLights::PointLight, bool)> _apply_map_point;
		std::function<void()> _save_map_points;
		void setupMapLightsTab(QWidget* page);
		std::function<void(std::uint32_t)> _select_map_point;
		std::function<std::optional<glm::vec3>()> _map_point_position;
		std::function<void(glm::vec3 const&)> _move_map_point;
		std::size_t _inspected_map_point_index = 0;
		std::optional<std::uint32_t> _inspected_map_point;
		void setupRetailLightingSources(QVBoxLayout* layout);
		void refreshRetailLightingSource();
		void exportRetailLighting();
		QComboBox* _retail_source = nullptr;
		QComboBox* _zoneCondition = nullptr;
		QLabel* _skyDetails = nullptr;
		QStackedWidget* _retail_source_pages = nullptr;
		QLabel* _retail_source_path = nullptr;
		QLabel* _retail_source_help = nullptr;
		QWidget* _retail_adt_controls = nullptr;
		QPushButton* _retail_export = nullptr;
		QString _retail_output_path;
		struct TerrainLightTarget
		{
			TileIndex tile;
			int chunkX, chunkZ, sample;
			glm::vec3 position;
			bool rootShadow;
		};
		std::optional<TerrainLightTarget> _terrain_target;
		QLabel* _terrain_sample_label = nullptr;
		QPushButton* _paint_shadow = nullptr;
		QPushButton* _erase_shadow = nullptr;
		QPushButton* _clear_terrain_selection = nullptr;
		MapChunk* inspectedTerrainChunk() const;

		void editTerrainShadow(bool shadow);
		std::string getLightName(int light_id, bool global, bool light_zone = false);

		int _selected_sky_id = 0;
		QComboBox* _atmosphere_scope = nullptr;
		QCheckBox* _hold_atmosphere = nullptr;
		std::optional<glm::vec3> _atmosphere_list_origin;
		void refreshAtmosphereList(bool force = false);
		int selectedLightId() const;
		void selectRetailLight(int id, bool scrollToItem = true);
		Sky* get_selected_sky() const;
		SkyParam* editableParam();
		void closeColorEditors();
		bool _retail;

		std::vector<LightViewPreview*> LightsPreview;
		std::vector<LightViewEditor*> ActiveEditor;

		QWidget* _light_editing_widget;
		QWidget* _profile_controls;
		QWidget* _color_controls;
		QTabWidget* lightning_tabs;

		// QDial* _time_dial;
		QListWidget* _active_lights_tree;

		QLineEdit* _light_tree_filter;
		QListWidget* _light_tree;

		QPushButton* save_current_sky_button;
		QLabel* lightid_label;
		QLabel* _zone_light_vertex_label = nullptr;

		QCheckBox* global_light_chk;
		QCheckBox* zone_light_chk;
		QLineEdit* name_line_edit;
		QDoubleSpinBox* pos_x_spin;
		QDoubleSpinBox* pos_y_spin;
		QDoubleSpinBox* pos_z_spin;
		QDoubleSpinBox* inner_radius_spin;
		QDoubleSpinBox* outer_radius_spin;

		QLabel* _nb_param_users;
    QComboBox* param_combobox;
    QSlider* glow_slider;
    QCheckBox* highlight_sky_checkbox;

    QLineEdit* skybox_model_lineedit;
		QCheckBox* skybox_flag_1;
		QCheckBox* skybox_flag_2;

    QSlider* shallow_water_alpha_slider;
    QSlider* deep_water_alpha_slider;
    QSlider* shallow_ocean_alpha_slider;
    QSlider* deep_ocean_alpha_slider;

    void load_light_param(int param_id);
		void loadSelectSky(Sky* new_sky);
  };


}

#endif //NOGGIT_LIGHTEDITOR_HPP




